// SPDX-License-Identifier: AGPL-3.0-or-later
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

int btc_spawn(char *const argv[], int *child) {
    int fds[2];
    if (pipe(fds) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        dup2(fds[1], 1);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 2); if (null > 2) close(null); }
        close(fds[0]); close(fds[1]);
        for (int fd = 3; fd < 64; fd++) close(fd);
        unsetenv("LD_PRELOAD");
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    if (child) *child = pid;
    return fds[0];
}

int btc_capture(char *const argv[], char *buf, size_t cap) {
    if (cap == 0) return -1;
    int child = 0;
    int fd = btc_spawn(argv, &child);
    if (fd < 0) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t k = read(fd, buf + n, cap - 1 - n);
        if (k < 0) { if (errno == EINTR) continue; break; }
        if (k == 0) break;
        n += (size_t)k;
    }
    buf[n] = 0;
    close(fd);
    if (child > 0) waitpid(child, NULL, 0);
    return (int)n;
}
