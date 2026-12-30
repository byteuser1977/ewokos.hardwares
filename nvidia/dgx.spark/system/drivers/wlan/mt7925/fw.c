/* MT7925 firmware container parsing and MCU patch/RAM download. */
#include "mt7925.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MT_PATCH_PATH "/usr/lib/firmware/mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin"
#define MT_RAM_PATH   "/usr/lib/firmware/mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin"

int mt_fw_read_file(const char *path, u8 **out, u32 *out_len)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *buf;

    if (!f) {
        brcm_log("mt: cannot open %s\n", path);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    n = ftell(f);
    if (n <= 0 || n > 0x400000) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    buf = (u8 *)malloc((size_t)n);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_len = (u32)n;
    return 0;
}

static int patch_sem(struct mt_dev *d, u32 op)
{
    u32 req[1] = { op };
    int ret;

    ret = mt_mcu_send(d, MCU_CMD(MCU_CMD_PATCH_SEM_CONTROL), req, 4, true);
    if (ret < 0) {
        brcm_log("mt: patch sem op=%u cmd err=%d\n", (unsigned)op, ret);
        return -1000;
    }
    return d->mcu_status;
}

static int load_patch(struct mt_dev *d, const u8 *fw, u32 len)
{
    int sem, ret;
    u32 nreg, i;
    const struct mt_patch_hdr *hdr = (const struct mt_patch_hdr *)fw;

    for (int attempt = 0; attempt < 3; attempt++) {
        sem = patch_sem(d, 1);
        brcm_log("mt: patch sem get=%d attempt=%d\n", sem, attempt);
        if (sem == 1 || sem == 2)
            break;
        if (attempt < 2)
            usleep(100000);
    }
    if (sem == 1)                   /* PATCH_IS_DL: already downloaded */
        return 0;
    if (sem != 2)                   /* PATCH_NOT_DL_SEM_SUCCESS */
        return -1;

    nreg = get_unaligned_be32(&hdr->desc.n_region);
    brcm_log("mt: patch build=%.16s nreg=%u\n", hdr->build_date,
             (unsigned)nreg);
    if (nreg > 16)
        return -1;

    for (i = 0; i < nreg; i++) {
        const struct mt_patch_sec *sec =
            (const struct mt_patch_sec *)(fw + sizeof(*hdr) + i * sizeof(*sec));
        u32 type = get_unaligned_be32(&sec->type) & 0xffffu;
        u32 offs = get_unaligned_be32(&sec->offs);
        u32 addr = get_unaligned_be32(&sec->info.addr);
        u32 slen = get_unaligned_be32(&sec->info.len);
        u32 sinfo = get_unaligned_be32(&sec->info.sec_key_idx);
        u32 mode = DL_MODE_NEED_RSP;
        u32 enc = (sinfo >> 24) & 0xff;
        struct { u32 addr, len, mode; } __packed req;
        u32 off;

        if (type != 2) {
            brcm_log("mt: patch sec%u bad type %x\n", (unsigned)i, (unsigned)type);
            return -1;
        }
        if (offs + slen > len) {
            brcm_log("mt: patch sec%u out of range\n", (unsigned)i);
            return -1;
        }
        if (enc == 0) {
            /* plain */
        } else if (enc == 1) {
            mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
            mode |= MT_FP(DL_MODE_KEY_IDX, sinfo & 0xff);
        } else if (enc == 2) {
            mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV | BIT(6);
        } else {
            brcm_log("mt: patch sec%u unknown enc %u\n", (unsigned)i, (unsigned)enc);
            return -1;
        }
        brcm_log("mt: patch sec%u addr=%08x len=%u mode=%08x\n",
                 (unsigned)i, (unsigned)addr, (unsigned)slen, (unsigned)mode);
        req.addr = addr;
        req.len = slen;
        req.mode = mode;
        ret = mt_mcu_send(d, MCU_CMD((addr == 0x900000 || addr == 0xe0002800) ?
                          MCU_CMD_PATCH_START_REQ : MCU_CMD_TARGET_ADDRESS_LEN_REQ),
                          &req, sizeof(req), true);
        if (ret) {
            brcm_log("mt: init download failed %d\n", ret);
            return -1;
        }
        for (off = 0; off < slen; off += 4096) {
            u32 cur = slen - off > 4096 ? 4096 : slen - off;
            ret = mt_mcu_fw_scatter(d, fw + offs + off, cur);
            if (ret) {
                brcm_log("mt: scatter failed %d at %u\n", ret, (unsigned)off);
                return -1;
            }
        }
    }

    {
        u8 req[4] = { 0, 0, 0, 0 };
        ret = mt_mcu_send(d, MCU_CMD(MCU_CMD_PATCH_FINISH_REQ), req, 4, true);
        if (ret) {
            brcm_log("mt: patch finish cmd err=%d\n", ret);
            return -1;
        }
        brcm_log("mt: patch finish status=%d\n", d->mcu_status);
        if (d->mcu_status != 0)
            return -1;
    }

    sem = patch_sem(d, 0);
    brcm_log("mt: patch sem rel=%d\n", sem);
    if (sem != 3)
        return -1;
    return 0;
}

static int load_ram(struct mt_dev *d, const u8 *fw, u32 len)
{
    const struct mt_fw_trailer *tl;
    u32 nreg, i, offset = 0, override = 0;
    int ret;

    if (len < sizeof(*tl))
        return -1;
    tl = (const struct mt_fw_trailer *)(fw + len - sizeof(*tl));
    nreg = tl->n_region;
    brcm_log("mt: ram chip=%02x eco=%02x nreg=%u ver=%.10s\n",
             tl->chip_id, tl->eco_code, (unsigned)nreg, tl->fw_ver);
    if (nreg == 0 || nreg > 16)
        return -1;

    for (i = 0; i < nreg; i++) {
        const struct mt_fw_region *reg =
            (const struct mt_fw_region *)((const u8 *)tl -
                                          (nreg - i) * sizeof(*reg));
        u32 addr = reg->addr;
        u32 rlen = reg->len;
        u8 feat = reg->feature_set;
        u32 mode = DL_MODE_NEED_RSP;
        struct { u32 addr, len, mode; } __packed req;
        u32 off;

        brcm_log("mt: ram region%u addr=%08x len=%u feat=%02x\n",
                 (unsigned)i, (unsigned)addr, (unsigned)rlen, (unsigned)feat);
        if (offset + rlen > len)
            return -1;
        if (feat & FW_FEATURE_NON_DL) {
            offset += rlen;
            continue;
        }
        if (feat & FW_FEATURE_OVERRIDE_ADDR)
            override = addr;
        if (feat & FW_FEATURE_SET_ENCRYPT)
            mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
        if (feat & BIT(4))
            mode |= BIT(6);
        mode |= feat & FW_FEATURE_SET_KEY_IDX;

        req.addr = addr;
        req.len = rlen;
        req.mode = mode;
        ret = mt_mcu_send(d, MCU_CMD((addr == 0x900000 || addr == 0xe0002800) ?
                          MCU_CMD_PATCH_START_REQ : MCU_CMD_TARGET_ADDRESS_LEN_REQ),
                          &req, sizeof(req), true);
        if (ret) {
            brcm_log("mt: ram region%u init failed %d\n", (unsigned)i, ret);
            return -1;
        }
        for (off = 0; off < rlen; off += 4096) {
            u32 cur = rlen - off > 4096 ? 4096 : rlen - off;
            ret = mt_mcu_fw_scatter(d, fw + offset + off, cur);
            if (ret) {
                brcm_log("mt: ram scatter failed %d r%u off=%u\n", ret,
                         (unsigned)i, (unsigned)off);
                return -1;
            }
        }
        offset += rlen;
    }

    {
        struct { u32 option, addr; } __packed req;
        req.option = override ? FW_START_OVERRIDE : 0;
        req.addr = override;
        ret = mt_mcu_send(d, MCU_CMD(MCU_CMD_FW_START_REQ), &req, sizeof(req), true);
        if (ret) {
            brcm_log("mt: fw start cmd err=%d\n", ret);
            return -1;
        }
        brcm_log("mt: fw start option=%x addr=%08x\n",
                 (unsigned)req.option, (unsigned)req.addr);
    }
    return 0;
}

int mt_fw_load_and_download(struct mt_dev *d)
{
    u8 *patch = NULL, *ram = NULL;
    u32 plen = 0, rlen = 0;
    int ret;

    if (mt_fw_read_file(MT_PATCH_PATH, &patch, &plen) != 0)
        return -1;
    if (mt_fw_read_file(MT_RAM_PATH, &ram, &rlen) != 0) {
        free(patch);
        return -1;
    }
    brcm_log("mt: fw patch=%u ram=%u\n", (unsigned)plen, (unsigned)rlen);

    ret = load_patch(d, patch, plen);
    free(patch);
    if (ret) {
        brcm_log("mt: load patch failed %d\n", ret);
        free(ram);
        return ret;
    }
    ret = load_ram(d, ram, rlen);
    free(ram);
    if (ret) {
        brcm_log("mt: load ram failed %d\n", ret);
        return ret;
    }
    if (!mt_poll(d, MT_CONN_ON_MISC, 0x3, 0x3, 2000)) {
        brcm_log("mt: firmware ready timeout misc=%08x\n",
                 (unsigned)mt_rr(d, MT_CONN_ON_MISC));
        return -1;
    }
    brcm_log("mt: firmware ready misc=%08x\n",
             (unsigned)mt_rr(d, MT_CONN_ON_MISC));
    return 0;
}
