// Read-only probe of a usbdevfs_urb and its buffer from /proc/<pid>/mem.
// No ptrace stop: a privileged reader pread()s another process's mem live.
// usbdevfs_urb (LP64): type@0 endpoint@1 status@4 flags@8 buffer@16
//                      buffer_length@24 actual_length@28 ...
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>

static int memfd = -1;
static int rd(uint64_t addr, void *dst, int n) {
    return pread(memfd, dst, n, (off_t)addr) == n ? 0 : -1;
}
static double now(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
static int urb_fields(uint64_t p, uint8_t *ep, uint8_t *type,
                      uint64_t *buf, int32_t *blen, int32_t *alen) {
    uint8_t u[64];
    if (rd(p, u, 64)) return -1;
    *type = u[0]; *ep = u[1];
    memcpy(buf, u + 16, 8);
    memcpy(blen, u + 24, 4);
    memcpy(alen, u + 28, 4);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: urbread scan <pid> <ptr>...\n"
                        "       urbread poll <pid> <urbptr> <count> <interval_us>\n");
        return 2;
    }
    const char *mode = argv[1];
    pid_t pid = atoi(argv[2]);
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    memfd = open(path, O_RDONLY);
    if (memfd < 0) { perror("open mem"); return 1; }

    if (!strcmp(mode, "scan")) {
        for (int i = 3; i < argc; i++) {
            uint64_t p = strtoull(argv[i], 0, 16), buf; int32_t blen, alen;
            uint8_t ep, type;
            if (urb_fields(p, &ep, &type, &buf, &blen, &alen)) {
                printf("%s ERR\n", argv[i]); continue;
            }
            printf("urb=%s type=%u ep=0x%02x dir=%s buf=0x%llx blen=%d alen=%d",
                   argv[i], type, ep, (ep & 0x80) ? "IN" : "OUT",
                   (unsigned long long)buf, blen, alen);
            if (!(ep & 0x80) && blen > 0 && blen <= 128) {
                unsigned char b[128];
                if (!rd(buf, b, blen)) {
                    printf("  data=");
                    for (int j = 0; j < blen; j++) printf("%02x", b[j]);
                }
            }
            printf("\n");
        }
        return 0;
    }
    if (!strcmp(mode, "poll")) {
        uint64_t p = strtoull(argv[3], 0, 16);
        long count = atol(argv[4]), iv = atol(argv[5]);
        unsigned char prev[256]; int plen = -1;
        for (long k = 0; k < count; k++) {
            uint64_t buf; int32_t blen, alen; uint8_t ep, type;
            if (!urb_fields(p, &ep, &type, &buf, &blen, &alen)
                && blen > 0 && blen <= 256) {
                unsigned char b[256];
                if (!rd(buf, b, blen)) {
                    if (blen != plen || memcmp(b, prev, blen)) {
                        printf("%.6f %d ", now(), blen);
                        for (int j = 0; j < blen; j++) printf("%02x", b[j]);
                        printf("\n");
                        memcpy(prev, b, blen); plen = blen;
                    }
                }
            }
            usleep(iv);
        }
        return 0;
    }
    if (!strcmp(mode, "rawpoll")) {
        uint64_t buf = strtoull(argv[3], 0, 16);
        int32_t blen = atoi(argv[4]);
        long count = atol(argv[5]), iv = atol(argv[6]);
        if (blen < 1 || blen > 256) { fprintf(stderr, "bad len\n"); return 2; }
        unsigned char prev[256]; int have = 0;
        for (long k = 0; k < count; k++) {
            unsigned char b[256];
            if (!rd(buf, b, blen)) {
                if (!have || memcmp(b, prev, blen)) {
                    printf("%.6f %d ", now(), blen);
                    for (int j = 0; j < blen; j++) printf("%02x", b[j]);
                    printf("\n");
                    memcpy(prev, b, blen); have = 1;
                }
            }
            usleep(iv);
        }
        return 0;
    }
    if (!strcmp(mode, "trace")) {
        // stdin: strace -f -y -e trace=ioctl -p <pid> output.
        // For each SUBMITURB on fd31, read the fresh urb buffer now.
        char *line = NULL; size_t cap = 0; ssize_t nn;
        while ((nn = getline(&line, &cap, stdin)) > 0) {
            char *q = strstr(line, "USBDEVFS_SUBMITURB, 0x");
            if (q && strstr(line, "ioctl(31<")) {
                uint64_t p = strtoull(q + 20, 0, 16), buf; int32_t blen, alen;
                uint8_t ep, type;
                if (urb_fields(p, &ep, &type, &buf, &blen, &alen)) continue;
                if ((ep & 0x80) || blen < 1 || blen > 256) continue;
                unsigned char b[256];
                if (rd(buf, b, blen)) continue;
                printf("U %.6f ep%02x %d ", now(), ep, blen);
                for (int j = 0; j < blen; j++) printf("%02x", b[j]);
                printf("\n"); fflush(stdout);
                continue;
            }
            // ground-truth: sendto to 0x1c00 (sun_path ...\x30\x78\x31\x63\x30\x30)
            char *s = strstr(line, "sendto(");
            if (s && strstr(line, "\\x30\\x78\\x31\\x63\\x30\\x30")) {
                char *q1 = strchr(s, '"');
                if (q1) {
                    unsigned char pb[128]; int pl = 0; char *pp = q1 + 1;
                    while (*pp && *pp != '"' && pl < 128) {
                        if (pp[0] == '\\' && pp[1] == 'x') {
                            unsigned v; sscanf(pp + 2, "%2x", &v);
                            pb[pl++] = (unsigned char)v; pp += 4;
                        } else pp++;
                    }
                    if (pl >= 37) {
                        printf("T %.6f %d ", now(), pl);
                        for (int j = 0; j < pl; j++) printf("%02x", pb[j]);
                        printf("\n"); fflush(stdout);
                    }
                }
            }
        }
        return 0;
    }
    fprintf(stderr, "bad mode\n");
    return 2;
}
