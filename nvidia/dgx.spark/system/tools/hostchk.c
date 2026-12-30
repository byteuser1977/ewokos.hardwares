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
    if (d == NULL) return -1;
    out[0] = 0;
    while ((e = readdir(d)) != NULL && n < 10) {
        const char* nm = e->d_name;
        int len;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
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
        if (stat("/host/etc/hostname", &st) == 0) { mounted = 1; break; }
        usleep(100000);
    }
    if (!mounted) {
        dgx_out("hostchk: /host/etc/hostname not mounted\n");
        return 1;
    }
    i = list_dir("/host", list, sizeof(list));
    dgx_out("hostchk: /host entries=%d [%s]\n", i, list);
    i = list_dir("/host/etc", list, sizeof(list));
    dgx_out("hostchk: /host/etc entries=%d [%s]\n", i, list);
    {
        static const char* files[3] = { "/host/etc/hostname", "/host/etc/passwd", "/host/etc/os-release" };
        for (int k = 0; k < 3; k++) {
            int fd = open(files[k], O_RDONLY);
            if (fd >= 0) {
                char buf[129];
                int n = read(fd, buf, 128);
                close(fd);
                if (n < 0) n = 0;
                for (int j = 0; j < n; j++)
                    if (buf[j] == '\n' || buf[j] == '\r') buf[j] = ' ';
                buf[n] = 0;
                dgx_out("hostchk: %s read=%d [%s]\n", files[k], n, buf);
            } else {
                dgx_out("hostchk: %s open failed\n", files[k]);
            }
        }
        {
            int fd = open("/host/etc/hostname", O_WRONLY);
            int wr = -999;
            if (fd >= 0) {
                wr = (int)write(fd, "x", 1);
                close(fd);
            }
            dgx_out("hostchk: readonly test open=%d write=%d (%s)\n",
                    fd, wr, (fd < 0 || wr < 0) ? "rejected" : "ALLOWED");
        }
    }
    return 0;
}
