/* Run the kllm KUDA backend self-test on the DGX GPU via /dev/gpu. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ewoksys/proc.h>
#include <ewoksys/wait.h>
#include <ewoksys/klog.h>

int main(int argc, char** argv) {
    const char* cubin = argc > 1 ? argv[1] : "/models/kllm_ops.cubin";
    int fds[2];
    if (pipe(fds) != 0) {
        klog("kllmchk: pipe failed\n");
        return 1;
    }
    int pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[1]);
        for (int i = 0; i < 1200; i++) {
            if (access("/tmp/llmchk.done", F_OK) == 0)
                break;
            usleep(50000);
        }
        usleep(200000);
        chdir("/tmp");
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "/bin/kllm backendtest %s", cubin);
        if (proc_exec(cmd) != 0)
            exit(1);
        exit(0);
    }
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        klog("kllmchk: fork failed\n");
        return 1;
    }
    close(fds[1]);
    char buf[512];
    int n = 0;
    for (;;) {
        char ch;
        ssize_t r = read(fds[0], &ch, 1);
        if (r <= 0)
            break;
        if (ch == '\r')
            continue;
        if (ch == '\n' || n >= (int)sizeof(buf) - 1) {
            buf[n] = 0;
            if (n > 0)
                klog("kllmchk: %s\n", buf);
            n = 0;
        } else {
            buf[n++] = ch;
        }
    }
    if (n > 0) {
        buf[n] = 0;
        klog("kllmchk: %s\n", buf);
    }
    close(fds[0]);
    int rc = ewok_waitpid(pid);
    klog("kllmchk: done rc=%d ok=%d\n", rc, rc == 0);
    return rc == 0 ? 0 : 1;
}
