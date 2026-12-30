#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <bsp/bsp_nvme.h>
#include <dgx_diag.h>

static uint32_t g_lba;
static uint64_t g_part;

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t* p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int read_bytes(uint64_t off, void* buf, uint32_t len) {
    uint8_t* out = (uint8_t*)buf;
    uint8_t bounce[4096];
    while (len > 0) {
        uint64_t slba = off / g_lba;
        uint32_t o = (uint32_t)(off % g_lba);
        if (o == 0 && len >= g_lba) {
            uint32_t n = len / g_lba;
            if (n > 0x7fffffffu) n = 0x7fffffffu;
            if (bsp_nvme_read(slba, out, n) != (int32_t)n) return -1;
            uint32_t bytes = n * g_lba;
            out += bytes; off += bytes; len -= bytes;
        } else {
            uint32_t n = g_lba - o;
            if (n > len) n = len;
            if (bsp_nvme_read(slba, bounce, 1) != 1) return -1;
            memcpy(out, bounce + o, n);
            out += n; off += n; len -= n;
        }
    }
    return 0;
}

typedef struct {
    uint32_t bs;
    uint32_t inodes_per_group;
    uint32_t inode_size;
    uint32_t desc_size;
    uint32_t gdt_block;
    uint64_t inode_table0;
    uint32_t feature_incompat;
} fs_t;

static fs_t g_fs;

static int load_fs(uint64_t part_byte) {
    uint8_t sb[1024];
    if (read_bytes(part_byte + 1024, sb, sizeof(sb)) != 0) return -1;
    if (rd16(sb + 56) != 0xef53) return -1;
    uint32_t log_bs = rd32(sb + 24);
    g_fs.bs = 1024u << (log_bs & 7u);
    if (g_fs.bs < 1024 || g_fs.bs > 4096) return -1;
    g_fs.inodes_per_group = rd32(sb + 40);
    g_fs.inode_size = rd16(sb + 88);
    if (g_fs.inode_size == 0) g_fs.inode_size = 128;
    g_fs.feature_incompat = rd32(sb + 96);
    g_fs.desc_size = 32;
    if (g_fs.feature_incompat & 0x80u) {
        uint16_t ds = rd16(sb + 254);
        if (ds >= 64) g_fs.desc_size = ds;
    }
    uint32_t first_data = rd32(sb + 20);
    g_fs.gdt_block = first_data + 1;
    g_part = part_byte;
    uint8_t gd[64];
    memset(gd, 0, sizeof(gd));
    if (read_bytes(part_byte + (uint64_t)g_fs.gdt_block * g_fs.bs, gd, 64) != 0)
        return -1;
    uint64_t it = rd32(gd + 8);
    if (g_fs.desc_size >= 64)
        it |= ((uint64_t)rd32(gd + 40) << 32);
    g_fs.inode_table0 = it;
    return 0;
}

static int read_inode(uint32_t ino, uint8_t* raw) {
    if (ino == 0) return -1;
    uint32_t group = (ino - 1) / g_fs.inodes_per_group;
    uint32_t idx = (ino - 1) % g_fs.inodes_per_group;
    uint8_t gd[64];
    memset(gd, 0, sizeof(gd));
    if (read_bytes(g_part + (uint64_t)g_fs.gdt_block * g_fs.bs +
            (uint64_t)group * g_fs.desc_size, gd, g_fs.desc_size > 64 ? 64 : g_fs.desc_size) != 0)
        return -1;
    uint64_t it = rd32(gd + 8);
    if (g_fs.desc_size >= 64)
        it |= ((uint64_t)rd32(gd + 40) << 32);
    uint64_t off = g_part + it * g_fs.bs + (uint64_t)idx * g_fs.inode_size;
    if (read_bytes(off, raw, g_fs.inode_size > 256 ? 256 : g_fs.inode_size) != 0)
        return -1;
    return 0;
}

static int extent_find(const uint8_t* node, uint32_t lblk, uint32_t* out_phys) {
    if (rd16(node) != 0xf30a) return -1;
    uint16_t entries = rd16(node + 2);
    uint16_t depth = rd16(node + 6);
    if (entries > 1024) return -1;
    const uint8_t* e = node + 12;
    for (uint32_t i = 0; i < entries; i++, e += 12) {
        if (depth == 0) {
            uint32_t eb = rd32(e);
            uint16_t len = rd16(e + 4);
            if (len & 0x8000u) { len &= 0x7fffu; if (len == 0) len = 32768; }
            uint16_t hi = rd16(e + 6);
            uint32_t lo = rd32(e + 8);
            if (lblk >= eb && lblk < eb + len) {
                *out_phys = (uint32_t)(((uint64_t)hi << 32) | lo) + (lblk - eb);
                return 0;
            }
        } else {
            uint32_t eb = rd32(e);
            uint64_t leaf = rd32(e + 4) | ((uint64_t)rd16(e + 8) << 32);
            if (i + 1 < entries) {
                uint32_t nb = rd32(e + 12);
                if (lblk >= nb) continue;
            }
            uint8_t block[4096];
            if (g_fs.bs > sizeof(block)) return -1;
            if (read_bytes(g_part + leaf * g_fs.bs, block, g_fs.bs) != 0)
                return -1;
            return extent_find(block, lblk, out_phys);
        }
    }
    return -1;
}

static int map_block(const uint8_t* inode, uint32_t lblk, uint32_t* phys) {
    uint32_t flags = rd32(inode + 32);
    if (!(flags & 0x80000u)) return -1;
    return extent_find(inode + 40, lblk, phys);
}

static uint64_t inode_size_bytes(const uint8_t* inode) {
    uint64_t sz = rd32(inode + 4);
    uint16_t mode = rd16(inode + 0);
    if ((mode & 0xf000u) == 0x8000u)
        sz |= ((uint64_t)rd32(inode + 108) << 32);
    return sz;
}

static uint32_t dir_find(const uint8_t* dir_inode, const char* name) {
    uint64_t sz = inode_size_bytes(dir_inode);
    uint32_t nblocks = (uint32_t)((sz + g_fs.bs - 1) / g_fs.bs);
    uint32_t nlen = (uint32_t)strlen(name);
    uint8_t block[4096];
    for (uint32_t b = 0; b < nblocks; b++) {
        uint32_t phys = 0;
        if (map_block(dir_inode, b, &phys) != 0) continue;
        if (read_bytes(g_part + (uint64_t)phys * g_fs.bs, block, g_fs.bs) != 0)
            continue;
        uint32_t off = 0;
        while (off + 8 <= g_fs.bs) {
            uint32_t ino = rd32(block + off);
            uint16_t rec = rd16(block + off + 4);
            uint8_t nl = block[off + 6];
            if (rec < 8 || (rec & 3u) != 0 || off + rec > g_fs.bs) break;
            if (ino != 0 && nl == nlen && nl > 0 && off + 8 + nl <= g_fs.bs &&
                    memcmp(block + off + 8, name, nlen) == 0)
                return ino;
            off += rec;
        }
    }
    return 0;
}

static void norm_path(const char* in, char* out, int outsz) {
    const char* p = in;
    int o = 0;
    out[0] = 0;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* st = p;
        while (*p && *p != '/') p++;
        int len = (int)(p - st);
        if (len == 1 && st[0] == '.') continue;
        if (len == 2 && st[0] == '.' && st[1] == '.') {
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            out[o] = 0;
            continue;
        }
        if (o + len + 2 < outsz) {
            out[o++] = '/';
            memcpy(out + o, st, (size_t)len);
            o += len;
            out[o] = 0;
        }
    }
    if (o == 0) { out[0] = '/'; out[1] = 0; }
}

static int read_inode_data(const uint8_t* inode, uint32_t off, uint8_t* buf, uint32_t len);

static int lookup_depth(const char* path, uint32_t* out_ino, int depth) {
    uint32_t cur = 2;
    uint8_t ino_buf[256];
    const char* p = path;
    char base[256];
    base[0] = 0;
    if (depth > 6) return -1;
    while (*p == '/') p++;
    while (*p) {
        char comp[128];
        int n = 0;
        while (*p && *p != '/' && n < (int)sizeof(comp) - 1)
            comp[n++] = *p++;
        comp[n] = 0;
        while (*p == '/') p++;
        if (read_inode(cur, ino_buf) != 0) return -1;
        uint32_t next = dir_find(ino_buf, comp);
        if (next == 0) return -1;
        if (read_inode(next, ino_buf) == 0 &&
                (rd16(ino_buf + 0) & 0xf000u) == 0xa000u) {
            uint64_t sz = inode_size_bytes(ino_buf);
            char target[128];
            if (sz > 0 && sz < sizeof(target)) {
                int got = -1;
                if (rd32(ino_buf + 32) & 0x80000u) {
                    got = read_inode_data(ino_buf, 0, (uint8_t*)target, (uint32_t)sz);
                } else if (sz <= 60) {
                    memcpy(target, ino_buf + 40, (size_t)sz);
                    got = (int)sz;
                }
                if (got == (int)sz) {
                    char combined[512], normalized[512];
                    int l = 0;
                    target[sz] = 0;
                    if (target[0] == '/') {
                        while (target[l] && l < (int)sizeof(combined) - 3) {
                            combined[l] = target[l]; l++;
                        }
                    } else {
                        int bl = 0;
                        while (base[bl] && bl < (int)sizeof(combined) - 3) {
                            combined[l++] = base[bl++];
                        }
                        if (l == 0) combined[l++] = '/';
                        combined[l++] = '/';
                        for (int ti = 0; target[ti] && l < (int)sizeof(combined) - 3; ti++)
                            combined[l++] = target[ti];
                    }
                    if (*p && l < (int)sizeof(combined) - 3) combined[l++] = '/';
                    while (*p && l < (int)sizeof(combined) - 3)
                        combined[l++] = *p++;
                    combined[l] = 0;
                    norm_path(combined, normalized, (int)sizeof(normalized));
                    return lookup_depth(normalized, out_ino, depth + 1);
                }
            }
        }
        cur = next;
        if (depth >= 0) {
            int bl = (int)strlen(base);
            if (bl + n + 2 < (int)sizeof(base)) {
                base[bl++] = '/';
                memcpy(base + bl, comp, (size_t)n);
                base[bl + n] = 0;
            }
        }
    }
    *out_ino = cur;
    return 0;
}

static int lookup_path(const char* path, uint32_t* out_ino) {
    return lookup_depth(path, out_ino, 0);
}

static int read_inode_data(const uint8_t* inode, uint32_t off, uint8_t* buf, uint32_t len) {
    uint64_t sz = inode_size_bytes(inode);
    if (off >= sz) return 0;
    if ((uint64_t)off + len > sz) len = (uint32_t)(sz - off);
    uint8_t block[4096];
    uint32_t done = 0;
    while (done < len) {
        uint32_t pos = off + done;
        uint32_t lblk = pos / g_fs.bs;
        uint32_t boff = pos % g_fs.bs;
        uint32_t phys = 0;
        if (map_block(inode, lblk, &phys) != 0) return -1;
        if (read_bytes(g_part + (uint64_t)phys * g_fs.bs, block, g_fs.bs) != 0)
            return -1;
        uint32_t n = g_fs.bs - boff;
        if (n > len - done) n = len - done;
        memcpy(buf + done, block + boff, n);
        done += n;
    }
    return (int)done;
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (bsp_nvme_init() != 0) {
        dgx_out("ext4probe: nvme init failed\n");
        return 1;
    }
    g_lba = bsp_nvme_get_block_size();
    if (g_lba < 512 || g_lba > 4096) g_lba = 512;
    /* find first ext4 partition via GPT */
    static uint8_t ents[16384];
    uint8_t hdr[512];
    uint64_t part_lba = 0;
    if (read_bytes((uint64_t)g_lba, hdr, 512) == 0 && memcmp(hdr, "EFI PART", 8) == 0) {
        uint64_t entry_lba = rd64(hdr + 72);
        uint32_t cnt = rd32(hdr + 80), esz = rd32(hdr + 84);
        if (cnt > 0 && cnt <= 128 && esz >= 128 && esz <= 512) {
            if (read_bytes(entry_lba * g_lba, ents, cnt * esz) == 0) {
                for (uint32_t i = 0; i < cnt; i++) {
                    uint8_t* e = ents + i * esz;
                    int used = 0;
                    for (int j = 0; j < 16; j++) used |= e[j];
                    if (!used) continue;
                    uint64_t first = rd64(e + 32);
                    uint8_t sb[1024];
                    if (first == 0) continue;
                    if (read_bytes(first * g_lba + 1024, sb, sizeof(sb)) != 0) continue;
                    if (rd16(sb + 56) == 0xef53 && (rd32(sb + 96) & 0x40u)) {
                        part_lba = first;
                        break;
                    }
                }
            }
        }
    }
    if (part_lba == 0) {
        dgx_out("ext4probe: no ext4 partition found\n");
        return 1;
    }
    if (load_fs(part_lba * g_lba) != 0) {
        dgx_out("ext4probe: load_fs failed part_lba=%llu\n", (unsigned long long)part_lba);
        return 1;
    }
    dgx_out("ext4probe: ext4 part_lba=%llu bs=%u inode_size=%u incompat=0x%x\n",
            (unsigned long long)part_lba, g_fs.bs, g_fs.inode_size, g_fs.feature_incompat);
    /* list root */
    {
        uint8_t root[256], block[4096], names[192];
        int pos = 0, n = 0;
        uint32_t root_blk = 0;
        names[0] = 0;
        if (read_inode(2, root) == 0 && map_block(root, 0, &root_blk) == 0 &&
                read_bytes(g_part + (uint64_t)root_blk * g_fs.bs, block, g_fs.bs) == 0) {
            uint32_t off = 0;
            while (off + 8 <= g_fs.bs && n < 12) {
                uint32_t ino = rd32(block + off);
                uint16_t rec = rd16(block + off + 4);
                uint8_t nl = block[off + 6];
                if (rec < 8 || (rec & 3u) != 0 || off + rec > g_fs.bs) break;
                if (ino != 0 && nl > 0 && nl < 64 && off + 8 + nl <= g_fs.bs) {
                    if (pos + nl + 2 < (int)sizeof(names)) {
                        if (pos > 0) names[pos++] = ',';
                        memcpy(names + pos, block + off + 8, nl);
                        pos += nl;
                        names[pos] = 0;
                    }
                    n++;
                }
                off += rec;
            }
        }
        dgx_out("ext4probe: root entries=%d [%s]\n", n, names);
    }
    /* read /etc/os-release and /etc/hostname */
    {
        static const char* paths[3] = { "/etc/os-release", "/etc/hostname", "/etc/passwd" };
        for (int k = 0; k < 3; k++) {
            uint32_t ino = 0;
            uint8_t ib[256], data[129];
            if (lookup_path(paths[k], &ino) == 0 && read_inode(ino, ib) == 0) {
                memset(data, 0, sizeof(data));
                int n = read_inode_data(ib, 0, data, 128);
                for (int j = 0; j < n && j < 128; j++)
                    if (data[j] == '\n' || data[j] == '\r') data[j] = ' ';
                data[n > 0 ? (n < 128 ? n : 128) : 0] = 0;
                dgx_out("ext4probe: %s ino=%u mode=0x%x flags=0x%x size=%llu read=%d [%s]\n",
                        paths[k], ino, rd16(ib) & 0xf000u, rd32(ib + 32),
                        (unsigned long long)inode_size_bytes(ib), n, (char*)data);
            } else {
                dgx_out("ext4probe: %s not found\n", paths[k]);
            }
        }
    }
    return 0;
}
