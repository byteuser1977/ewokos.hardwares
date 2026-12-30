#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/vdevice.h>

static int zero_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)offset; (void)p;
    if (size <= 0)
        return 0;
    memset(buf, 0, (size_t)size);
    return size;
}

static int zero_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* info,
        const void* buf, int size, off_t offset, void* p) {
    (void)dev; (void)fd; (void)from_pid; (void)info; (void)buf;
    (void)offset; (void)p;
    return size < 0 ? 0 : size;
}

int main(int argc, char** argv) {
    const char* mnt = (argc > 1) ? argv[1] : "/dev/zero";
    vdevice_t dev;
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "zero");
    dev.read = zero_read;
    dev.write = zero_write;
    device_run(&dev, mnt, FS_TYPE_CHAR, 0666, false);
    return 0;
}
