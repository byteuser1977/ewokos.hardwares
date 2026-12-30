#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ewoksys/klog.h>
#include <ewoksys/vdevice.h>
#include <dgx_diag.h>

/* tinyjson emits pretty-printed json ("key": "value"), so parse with
 * whitespace tolerance instead of matching compact substrings. */
static const char* json_field(const char* p, const char* key,
        char* out, int outsz) {
    char pat[40];
    const char* q;
    int n = 0;
    if (out != NULL && outsz > 0)
        out[0] = 0;
    if (p == NULL)
        return NULL;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(p, pat);
    if (p == NULL)
        return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != ':')
        return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p == '"') {
        p++;
        q = p;
        while (*q != 0 && *q != '"')
            q++;
        if (out != NULL && outsz > 0) {
            n = (int)(q - p);
            if (n > outsz - 1)
                n = outsz - 1;
            memcpy(out, p, (size_t)n);
            out[n] = 0;
        }
        return *q ? q + 1 : q;
    }
    return p;
}

static int iface_find_ip(const char* json, char* ip, int ipsz,
        char* gw, int gwsz) {
    const char* p = json;
    char cur[32];
    ip[0] = 0;
    gw[0] = 0;
    while (p != NULL) {
        p = json_field(p, "ip", cur, sizeof(cur));
        if (p == NULL)
            break;
        if (cur[0] != 0 && strncmp(cur, "127.", 4) != 0 &&
                strncmp(cur, "169.254.72.", 11) != 0) {
            snprintf(ip, (size_t)ipsz, "%s", cur);
            if (json_field(p, "gateway", gw, gwsz) == NULL)
                gw[0] = 0;
            return 1;
        }
    }
    return 0;
}

static uint16_t icmp_checksum(void* b, int len) {
    uint16_t* buf = (uint16_t*)b;
    uint32_t sum = 0;
    uint16_t result;
    for (sum = 0; len > 1; len -= 2)
        sum += *buf++;
    if (len == 1)
        sum += *(unsigned char*)buf;
    sum = (sum >> 16) + (sum & 0xFFFF);
    sum += (sum >> 16);
    result = (uint16_t)~sum;
    return result;
}

typedef struct {
    uint8_t type;
    uint8_t code;
    uint16_t checksum;
    uint16_t id;
    uint16_t seq;
} icmp_hdr_t;

static int ping_once(const char* ip, uint16_t seq, long* rtt_ms) {
    int fd, n;
    struct sockaddr_in addr, raddr;
    socklen_t alen = sizeof(raddr);
    struct timeval tv, t0, t1;
    uint8_t pkt[64], rbuf[512];
    icmp_hdr_t* h = (icmp_hdr_t*)pkt;
    if (rtt_ms) *rtt_ms = -1;
    fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (fd < 0) return -1;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, ip, &addr.sin_addr) <= 0) {
        close(fd);
        return -2;
    }
    memset(pkt, 0, sizeof(pkt));
    h->type = 8;
    h->code = 0;
    h->id = (uint16_t)(getpid() & 0xFFFF);
    h->seq = htons(seq);
    for (int i = 8; i < 40; i++) pkt[i] = (uint8_t)i;
    h->checksum = icmp_checksum(pkt, 40);
    gettimeofday(&t0, NULL);
    if (sendto(fd, pkt, 40, 0, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -3;
    }
    n = (int)recvfrom(fd, rbuf, sizeof(rbuf), 0,
            (struct sockaddr*)&raddr, &alen);
    gettimeofday(&t1, NULL);
    close(fd);
    if (n < 8) return -4;
    {
        int ihl = (rbuf[0] & 0x0f) * 4;
        uint8_t type;
        uint16_t rseq;
        if (n < ihl + 8) return -4;
        type = rbuf[ihl];
        rseq = (uint16_t)((rbuf[ihl + 6] << 8) | rbuf[ihl + 7]);
        if (type != 0 || rseq != seq) return -5;
    }
    if (rtt_ms) {
        long sec = t1.tv_sec - t0.tv_sec;
        long usec = t1.tv_usec - t0.tv_usec;
        if (usec < 0) { sec--; usec += 1000000; }
        *rtt_ms = sec * 1000 + usec / 1000;
    }
    return 0;
}

static int tcp_banner(const char* ip, int port, char* banner, int bsz) {
    int fd, n;
    struct sockaddr_in addr;
    struct timeval tv;
    banner[0] = 0;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) <= 0) {
        close(fd);
        return -2;
    }
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -3;
    }
    n = (int)recv(fd, banner, (size_t)(bsz - 1), 0);
    close(fd);
    if (n <= 0) return -4;
    banner[n] = 0;
    while (n > 0 && (banner[n - 1] == '\n' || banner[n - 1] == '\r'))
        banner[--n] = 0;
    return 0;
}


static int http_get(const char* host, char* line, int linesz) {
    struct hostent* he;
    struct sockaddr_in a;
    struct timeval tv;
    int fd, rl, n;
    char req[160], buf[256];
    he = gethostbyname(host);
    if (he == NULL || he->h_addr_list == NULL || he->h_addr_list[0] == NULL)
        return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(80);
    memcpy(&a.sin_addr, he->h_addr_list[0], sizeof(a.sin_addr));
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -2;
    tv.tv_sec = 4;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr*)&a, sizeof(a)) != 0) {
        close(fd);
        return -3;
    }
    rl = snprintf(req, sizeof(req),
            "GET / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", host);
    if (send(fd, req, rl, 0) != rl) {
        close(fd);
        return -4;
    }
    n = (int)recv(fd, buf, sizeof(buf) - 1, 0);
    close(fd);
    if (n <= 0) return -5;
    buf[n] = 0;
    {
        char* nl = strchr(buf, '\n');
        if (nl != NULL) *nl = 0;
        nl = strchr(buf, '\r');
        if (nl != NULL) *nl = 0;
    }
    snprintf(line, (size_t)linesz, "%s", buf);
    if (strncmp(buf, "HTTP/", 5) == 0)
        return atoi(buf + 9);
    return -6;
}

int main(int argc, char** argv) {
    struct stat st;
    char cur[32], last[32];
    char ssid[40];
    char ip[32], gw[32];
    char banner[128];
    int i, wlan_ok = 0, ip_ok = 0, ping_ok = 0, remote_tcp = 0, local_tcp = 0;
    const char* tcp_host = (argc > 1) ? argv[1] : NULL;
    int tcp_port = (argc > 2) ? atoi(argv[2]) : 22;

    last[0] = 0;
    for (i = 0; i < 900; i++) {
        char* r = dev_cmd("/dev/wl0", "state");
        if (r != NULL) {
            if (json_field(r, "state", cur, sizeof(cur)) != NULL) {
                if (strcmp(cur, last) != 0) {
                    dgx_out("netchk: wlan state=%s\n", cur);
                    snprintf(last, sizeof(last), "%s", cur);
                }
                if (strcmp(cur, "connected") == 0) {
                    ssid[0] = 0;
                    json_field(r, "ssid", ssid, sizeof(ssid));
                    dgx_out("netchk: wlan connected ssid=%s\n", ssid);
                    wlan_ok = 1;
                    free(r);
                    break;
                }
            }
            free(r);
        }
        usleep(100000);
    }
    if (!wlan_ok)
        dgx_out("netchk: wlan not connected state=%s\n", last);

    for (i = 0; i < 600; i++) {
        if (stat("/dev/net0", &st) == 0) break;
        usleep(100000);
    }
    for (i = 0; i < 300; i++) {
        char* r = dev_cmd("/dev/net0", "ip");
        if (r != NULL) {
            if (iface_find_ip(r, ip, sizeof(ip), gw, sizeof(gw))) {
                dgx_out("netchk: net ip=%s gw=%s\n", ip, gw[0] ? gw : "-");
                ip_ok = 1;
                free(r);
                break;
            }
            free(r);
        }
        usleep(100000);
    }
    if (!ip_ok) {
        dgx_out("netchk: no dhcp ip yet\n");
    } else if (gw[0] != 0) {
        long rtt = -1;
        int r = ping_once(gw, 1, &rtt);
        if (r == 0) {
            dgx_out("netchk: ping gw=%s ok=1 rtt=%ldms\n", gw, rtt);
            ping_ok = 1;
        } else {
            dgx_out("netchk: ping gw=%s fail=%d\n", gw, r);
        }
    }
    if (ip_ok && tcp_host == NULL && gw[0] != 0 && strcmp(gw, "0.0.0.0") != 0)
        tcp_host = gw;
    if (ip_ok && tcp_host != NULL) {
        int r = tcp_banner(tcp_host, tcp_port, banner, sizeof(banner));
        if (r == 0) {
            dgx_out("netchk: tcp %s:%d ok=1 [%s]\n", tcp_host, tcp_port, banner);
            remote_tcp = 1;
        } else {
            dgx_out("netchk: tcp %s:%d fail=%d\n", tcp_host, tcp_port, r);
        }
    }
    for (i = 0; i < 50; i++) {
        int r = tcp_banner("127.0.0.1", 22, banner, sizeof(banner));
        if (r == 0) {
            dgx_out("netchk: tcp local:22 ok=1 [%s]\n", banner);
            local_tcp = 1;
            break;
        }
        usleep(100000);
    }
    if (!local_tcp)
        dgx_out("netchk: tcp local:22 fail\n");
    {
        struct hostent* he = gethostbyname("example.com");
        char dip[32] = "?";
        char hline[128] = "";
        int hrc;
        if (he != NULL && he->h_addr_list != NULL && he->h_addr_list[0] != NULL)
            inet_ntop(AF_INET, (struct in_addr*)he->h_addr_list[0],
                    dip, sizeof(dip));
        hrc = http_get("example.com", hline, sizeof(hline));
        dgx_out("netchk: dns example.com=%s http=%d [%s]\n", dip, hrc, hline);
    }
    dgx_out("netchk: done wlan=%d ip=%d ping=%d remote_tcp=%d local_tcp=%d\n",
            wlan_ok, ip_ok, ping_ok, remote_tcp, local_tcp);
    return 0;
}
