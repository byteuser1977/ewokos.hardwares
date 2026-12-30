
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>

#include <ewoksys/syscall.h>
#include <ewoksys/klog.h>
#include <ewoksys/charbuf.h>
#include "log.h"


#define RING_BUF_SIZE 16384
#define TEMP_BUF_SIZE 512

static charbuf_t *LogBuf;
static char *temp_buf;
static pthread_mutex_t mutex;
static char *log_file_path;
int brcm_log_debug = 0;

void log_init(void){
    LogBuf = charbuf_new(RING_BUF_SIZE);
    temp_buf = malloc(TEMP_BUF_SIZE);
    if (temp_buf)
        memset(temp_buf, 0, TEMP_BUF_SIZE);
    pthread_mutex_init(&mutex, NULL);
}

void brcm_log(const char *format, ...) {
    va_list ap;
    pthread_mutex_lock(&mutex);
    uint64_t ts = kernel_tic_ms(0);
    int len = snprintf(temp_buf, TEMP_BUF_SIZE, "%u:", (uint32_t)ts);
    size_t remain;

    if (len < 0)
        len = 0;
    if ((size_t)len >= TEMP_BUF_SIZE)
        len = TEMP_BUF_SIZE - 1;
    remain = TEMP_BUF_SIZE - (size_t)len;

    va_start(ap, format);
    vsnprintf(temp_buf + len, remain, format, ap);
    va_end(ap);

    int i = 0;
    while(temp_buf[i]!= '\0'){
        charbuf_push(LogBuf, temp_buf[i], true);
        i++;
    }
    /* sout must stay inside the critical section: temp_buf is shared and a
       concurrent brcm_log() would overwrite it right after unlock */
    sout(temp_buf, (uint32_t)i);
    pthread_mutex_unlock(&mutex);
}

void brcm_log_set_file(const char *path){
    if(log_file_path){
        free(log_file_path);
        log_file_path = NULL;
    }
    if(!path || !path[0])
        return;
    log_file_path = strdup(path);
    if(log_file_path){
        int fd = open(log_file_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if(fd >= 0)
            close(fd);
    }
}

void brcm_log_flush(void){
    if(!log_file_path)
        return;
    char *buf = brcm_get_log();
    if(!buf)
        return;
    int fd = open(log_file_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if(fd >= 0){
        size_t len = strlen(buf);
        while(len > 0){
            ssize_t n = write(fd, buf, len);
            if(n <= 0)
                break;
            buf += n;
            len -= (size_t)n;
        }
        close(fd);
    }
    free(buf);
}

char* brcm_get_log(void){
    char* buf = malloc(RING_BUF_SIZE);
   int ret, i = 0;

    pthread_mutex_lock(&mutex);
    while(true){
        ret =  charbuf_pop(LogBuf, &buf[i]);
        if(ret != 0)
            break;
        i++;
    };
    pthread_mutex_unlock(&mutex);
    buf[i] = '\0';
    return buf;
}
