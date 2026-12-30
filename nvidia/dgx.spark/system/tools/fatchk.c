#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>

static int list_dir(const char* path, char* out, int outsz) {
    DIR* d = opendir(path);
    struct dirent* e;
    int n = 0, pos = 0;
    if (d == NULL)
        return -1;
    out[0] = 0;
    while ((e = readdir(d)) != NULL && n < 12) {
        const char* nm = e->d_name;
        int len;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
            continue;
        len = (int)strlen(nm);
        if (pos + len + 2 < outsz) {
            if (pos > 0) out[pos++] = ',';
            memcpy(out + pos, nm, (size_t)len);
            pos += len;
            out[pos] = 0;
        }
        n++;
    }
    closedir(d);
    return n;
}

int main(int argc, char** argv) {
    struct stat st;
    int i, mounted = 0;
    char list[256];
    (void)argc; (void)argv;
    for (i = 0; i < 600; i++) {
        if (stat("/boot/EFI", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("fatchk: /boot/EFI not mounted\n");
        return 1;
    }
    i = list_dir("/boot", list, sizeof(list));
    dgx_out("fatchk: /boot entries=%d [%s]\n", i, list);
    i = list_dir("/boot/EFI", list, sizeof(list));
    dgx_out("fatchk: /boot/EFI entries=%d [%s]\n", i, list);
    i = list_dir("/boot/EFI/BOOT", list, sizeof(list));
    dgx_out("fatchk: /boot/EFI/BOOT entries=%d [%s]\n", i, list);
    {
        struct stat fst;
        int fd;
        memset(&fst, 0, sizeof(fst));
        stat("/boot/EFI/BOOT/BOOTAA64.EFI", &fst);
        fd = open("/boot/EFI/BOOT/BOOTAA64.EFI", O_RDONLY);
        if (fd >= 0) {
            unsigned char hdr[16];
            int n = read(fd, hdr, sizeof(hdr));
            close(fd);
            dgx_out("fatchk: BOOTAA64.EFI read=%d magic=%02x%02x size_stat=%llu\n",
                    n, n > 0 ? hdr[0] : 0, n > 1 ? hdr[1] : 0,
                    (unsigned long long)fst.st_size);
        } else {
            dgx_out("fatchk: BOOTAA64.EFI open failed\n");
        }
    }
    return 0;
}
