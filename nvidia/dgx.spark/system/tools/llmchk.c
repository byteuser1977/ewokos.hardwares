/* Run llm --selftest on the DGX GPU via /dev/gpu and mirror its output to
 * the kernel log so the result lands in SPARK.LOG. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <setenv.h>
#include <ewoksys/proc.h>
#include <ewoksys/wait.h>
#include <ewoksys/klog.h>

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : "llama";
    const char* cubin = argc > 2 ? argv[2] : "/models/ops.cubin";
    if (strcmp(only, "all") != 0)
        setenv("LLM_ONLY", only, 1);
    else
        unsetenv("LLM_ONLY");
    int fds[2];
    if (pipe(fds) != 0) {
        klog("llmchk: pipe failed\n");
        return 1;
    }
    int pid = fork();
    if (pid == 0) {
        close(fds[0]);
        usleep(5000000);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[1]);
        chdir("/tmp");
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "/bin/llm --selftest %s", cubin);
        if (proc_exec(cmd) != 0)
            exit(1);
        exit(0);
    }
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        klog("llmchk: fork failed\n");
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
            if (n > 0 && ((buf[0] == '=' && buf[1] == '=') ||
                          strstr(buf, "FAIL") || strstr(buf, "selftest:") ||
                          strstr(buf, "load failed") || strstr(buf, "cannot write") ||
                          strstr(buf, "fatal") || strstr(buf, "error") || strstr(buf, "uk:") ||
                          strstr(buf, "device 0:")))
                klog("llmchk: %s\n", buf);
            n = 0;
        } else {
            buf[n++] = ch;
        }
    }
    if (n > 0) {
        buf[n] = 0;
        if ((buf[0] == '=' && buf[1] == '=') || strstr(buf, "FAIL") ||
            strstr(buf, "selftest:") || strstr(buf, "load failed") ||
            strstr(buf, "cannot write") || strstr(buf, "fatal") ||
            strstr(buf, "error") || strstr(buf, "uk:") || strstr(buf, "device 0:"))
            klog("llmchk: %s\n", buf);
    }
    close(fds[0]);
    int rc = ewok_waitpid(pid);
    int donefd = open("/tmp/llmchk.done", O_CREAT | O_WRONLY, 0644);
    if (donefd >= 0)
        close(donefd);
    klog("llmchk: done only=%s rc=%d ok=%d\n", only, rc, rc == 0);
    return rc == 0 ? 0 : 1;
}
