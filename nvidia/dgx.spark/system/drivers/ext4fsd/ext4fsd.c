#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <ewoksys/klog.h>
#include <bsp/bsp_nvme.h>
#include <ewoksys/vdevice.h>
#include <fcntl.h>
#include <stdlib.h>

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


#define EXT4_PATH_CACHE 128
static struct {
    uint32_t ino;
    char path[256];
} g_pc[EXT4_PATH_CACHE];
static int g_pc_n;

static void pc_record(uint32_t ino, const char* path) {
    if (ino == 0 || path == NULL || path[0] == 0) return;
    for (int i = 0; i < g_pc_n; i++) {
        if (g_pc[i].ino == ino) {
            snprintf(g_pc[i].path, sizeof(g_pc[i].path), "%s", path);
            return;
        }
    }
    if (g_pc_n < EXT4_PATH_CACHE) {
        g_pc[g_pc_n].ino = ino;
        snprintf(g_pc[g_pc_n].path, sizeof(g_pc[g_pc_n].path), "%s", path);
        g_pc_n++;
    }
}

static const char* pc_get(uint32_t ino) {
    for (int i = 0; i < g_pc_n; i++)
        if (g_pc[i].ino == ino)
            return g_pc[i].path;
    return (ino == 2) ? "/" : NULL;
}

static void fill_stat_from_inode(const uint8_t* ib, node_stat_t* st) {
    uint16_t mode = rd16(ib);
    uint32_t mt = rd32(ib + 16);
    memset(st, 0, sizeof(*st));
    st->size = inode_size_bytes(ib);
    st->mtime = st->ctime = st->atime = mt;
    st->uid = 0;
    st->gid = 0;
    st->links_count = rd16(ib + 26);
    if ((mode & 0xf000u) == 0x4000u)
        st->mode = 0x4000 | 0555;
    else
        st->mode = 0x8000 | 0444;
}

static int fill_fsinfo(uint32_t ino, const char* name, fsinfo_t* info) {
    uint8_t ib[256];
    if (read_inode(ino, ib) != 0)
        return -1;
    memset(info, 0, sizeof(*info));
    if (name != NULL) {
        int len = (int)strlen(name);
        if (len >= FS_NODE_NAME_MAX) len = FS_NODE_NAME_MAX - 1;
        memcpy(info->name, name, (size_t)len);
    }
    fill_stat_from_inode(ib, &info->stat);
    info->type = ((rd16(ib) & 0xf000u) == 0x4000u) ? FS_TYPE_DIR : FS_TYPE_FILE;
    info->data = ino;
    return 0;
}

static int ext4_mount(vdevice_t* dev, fsinfo_t* info, void* p) {
    uint8_t ib[256];
    (void)dev; (void)p;
    if (read_inode(2, ib) != 0)
        return -1;
    fill_stat_from_inode(ib, &info->stat);
    info->type = FS_TYPE_DIR;
    info->data = 2;
    info->state |= FS_STATE_KIDS_LOADED;
    pc_record(2, "/");
    return 0;
}

static int ext4_get(vdevice_t* dev, int from_pid, const char* fname, fsinfo_t* info, void* p) {
    char path[512];
    uint32_t ino = 0;
    (void)dev; (void)from_pid; (void)p;
    if (fname == NULL || fname[0] == 0 || strcmp(fname, "/") == 0) {
        return fill_fsinfo(2, "", info);
    }
    if (fname[0] == '/') {
        snprintf(path, sizeof(path), "%s", fname);
    } else {
        snprintf(path, sizeof(path), "/%s", fname);
    }
    if (lookup_path(path, &ino) != 0)
        return -1;
    pc_record(ino, path);
    {
        const char* base = fname + strlen(fname);
        while (base > fname && base[-1] != '/') base--;
        return fill_fsinfo(ino, base, info);
    }
}

static fsinfo_t* ext4_kids(vdevice_t* dev, fsinfo_t* info_dir, uint32_t* num, void* p) {
    uint32_t dir_ino = (uint32_t)info_dir->data;
    uint8_t ib[256];
    uint8_t block[4096];
    fsinfo_t* ret = NULL;
    uint32_t count = 0;
    (void)dev; (void)p;
    *num = 0;
    if (dir_ino == 0) dir_ino = 2;
    if (read_inode(dir_ino, ib) != 0)
        return NULL;
    if ((rd16(ib) & 0xf000u) != 0x4000u)
        return NULL;
    uint64_t sz = inode_size_bytes(ib);
    uint32_t nblocks = (uint32_t)((sz + g_fs.bs - 1) / g_fs.bs);
    for (uint32_t b = 0; b < nblocks; b++) {
        uint32_t phys = 0;
        if (map_block(ib, b, &phys) != 0) continue;
        if (read_bytes(g_part + (uint64_t)phys * g_fs.bs, block, g_fs.bs) != 0)
            continue;
        uint32_t off = 0;
        while (off + 8 <= g_fs.bs) {
            uint32_t ino = rd32(block + off);
            uint16_t rec = rd16(block + off + 4);
            uint8_t nl = block[off + 6];
            if (rec < 8 || (rec & 3u) != 0 || off + rec > g_fs.bs) break;
            if (ino != 0 && nl > 0 && nl < 128 && off + 8 + nl <= g_fs.bs) {
                const uint8_t* nm = block + off + 8;
                int ok = 1;
                for (uint32_t j = 0; j < nl; j++) {
                    uint8_t c = nm[j];
                    if (c < 0x20 || c >= 0x7f || c == '/') { ok = 0; break; }
                }
                if (ok && !((nl == 1 && nm[0] == '.') ||
                        (nl == 2 && nm[0] == '.' && nm[1] == '.'))) {
                    char name[FS_NODE_NAME_MAX];
                    uint32_t l = nl < FS_NODE_NAME_MAX ? nl : FS_NODE_NAME_MAX - 1;
                    memcpy(name, nm, l);
                    name[l] = 0;
                    uint32_t use_ino = ino;
                    uint8_t cib[256];
                    const char* dpath = pc_get(dir_ino);
                    if (read_inode(ino, cib) == 0 &&
                            (rd16(cib) & 0xf000u) == 0xa000u && dpath != NULL) {
                        char full[512];
                        snprintf(full, sizeof(full), "%s/%s", dpath, name);
                        uint32_t tino = 0;
                        if (lookup_path(full, &tino) == 0)
                            use_ino = tino;
                    }
                    fsinfo_t* nf = realloc(ret, sizeof(fsinfo_t) * (count + 1));
                    if (nf != NULL) {
                        ret = nf;
                        if (fill_fsinfo(use_ino, name, &ret[count]) == 0) {
                            if (FS_IS_TYPE(ret[count].type, FS_TYPE_DIR)) {
                                char dp[256];
                                if (dpath == NULL)
                                    snprintf(dp, sizeof(dp), "/%s", name);
                                else
                                    snprintf(dp, sizeof(dp), "%s/%s",
                                            strcmp(dpath, "/") == 0 ? "" : dpath, name);
                                pc_record(use_ino, dp);
                            }
                            count++;
                        }
                    }
                }
            }
            off += rec;
        }
    }
    if (ret == NULL)
        ret = (fsinfo_t*)malloc(sizeof(fsinfo_t));
    *num = count;
    return ret;
}

static int ext4_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    uint32_t ino = (uint32_t)info->data;
    uint8_t ib[256];
    int n;
    (void)dev; (void)fd; (void)from_pid; (void)p;
    if (ino == 0) ino = 2;
    if (size <= 0 || offset < 0)
        return 0;
    if (read_inode(ino, ib) != 0)
        return -1;
    n = read_inode_data(ib, (uint32_t)offset, (uint8_t*)buf, (uint32_t)size);
    return n;
}

static int ext4_open(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        int oflag, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)p;
    if ((oflag & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) != 0)
        return -1;
    return 0;
}

int main(int argc, char** argv) {
    const char* mnt_point = argc > 1 ? argv[1] : "/host";
    if (bsp_nvme_init() != 0) {
        klog("ext4fsd: nvme init failed\n");
        return -1;
    }
    g_lba = bsp_nvme_get_block_size();
    if (g_lba < 512 || g_lba > 4096) g_lba = 512;
    static uint8_t ents[16384];
    uint8_t hdr[512];
    uint64_t part_lba = 0;
    if (read_bytes((uint64_t)g_lba, hdr, 512) == 0 && memcmp(hdr, "EFI PART", 8) == 0) {
        uint64_t entry_lba = rd64(hdr + 72);
        uint32_t cnt = rd32(hdr + 80), esz = rd32(hdr + 84);
        if (cnt > 0 && cnt <= 128 && esz >= 128 && esz <= 512 &&
                read_bytes(entry_lba * g_lba, ents, cnt * esz) == 0) {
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
    if (part_lba == 0 || load_fs(part_lba * g_lba) != 0) {
        klog("ext4fsd: no ext4 partition found\n");
        return -1;
    }
    klog("ext4fsd: mounted ext4 part_lba=%llu bs=%u at %s\n",
            (unsigned long long)part_lba, g_fs.bs, mnt_point);
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "ext4fs");
    dev.mount = ext4_mount;
    dev.get = ext4_get;
    dev.kids = ext4_kids;
    dev.read = ext4_read;
    dev.open = ext4_open;
    device_run(&dev, mnt_point, FS_TYPE_DIR, 0555, true);
    return 0;
}
