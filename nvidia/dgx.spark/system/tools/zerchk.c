#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <ewoksys/klog.h>
#include <dgx_diag.h>

int main(void) {
    uint8_t buf[64];
    uint8_t out[4] = { 1, 2, 3, 4 };
    int fd, rn = -1, wn = -1, nz = -1, ok = 0, i;
    int frn = -1, fwn = 0, fnz = -1, fok = 0;
    memset(buf, 0xaa, sizeof(buf));
    fd = open("/dev/zero", O_RDWR);
    if (fd >= 0) {
        rn = (int)read(fd, buf, sizeof(buf));
        nz = 0;
        for (i = 0; i < (int)sizeof(buf); i++)
            if (buf[i] != 0)
                nz++;
        wn = (int)write(fd, out, sizeof(out));
        close(fd);
    }
    fd = open("/dev/full", O_RDWR);
    if (fd >= 0) {
        memset(buf, 0x55, sizeof(buf));
        frn = (int)read(fd, buf, sizeof(buf));
        fnz = 0;
        for (i = 0; i < (int)sizeof(buf); i++)
            if (buf[i] != 0)
                fnz++;
        fwn = (int)write(fd, out, sizeof(out));
        close(fd);
    }
    fok = (frn == (int)sizeof(buf) && fnz == 0 && fwn < 0);
    ok = (rn == (int)sizeof(buf) && nz == 0 && wn == (int)sizeof(out)) && fok;
    dgx_out("zerchk: zero read=%d nonzero=%d write=%d ok=%d\n", rn, nz, wn,
            rn == (int)sizeof(buf) && nz == 0 && wn == (int)sizeof(out));
    dgx_out("zerchk: full read=%d nonzero=%d write=%d ok=%d\n", frn, fnz, fwn, fok);
    dgx_out("zerchk: done ok=%d\n", ok);
    return ok ? 0 : 1;
}
