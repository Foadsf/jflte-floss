/* tinyhttpd: serve test files on 127.0.0.1:<port>; "/" -> page, anything else -> media,
 * with single-range support, for N requests.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: tinyhttpd port page.html media [requests]\n"); return 2; }
    int port = atoi(argv[1]), n = argc > 4 ? atoi(argv[4]) : 50;
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(s, (void *)&a, sizeof a) || listen(s, 8)) { perror("bind"); return 1; }
    signal(SIGCHLD, SIG_IGN);
    while (n--) {
        int c = accept(s, NULL, NULL); char req[4096] = { 0 }; if (c < 0) continue;
        if (fork()) { close(c); continue; }
        close(s);
        read(c, req, sizeof req - 1);
        { char *e = strpbrk(req, "\r\n"); char *rg = strstr(req, "Range:");
          fprintf(stderr, "%.*s | %.40s\n", e ? (int)(e - req) : 80, req, rg ? rg : "-"); }
        int page = !strncmp(req, "GET / ", 6);
        const char *path = page ? argv[2] : argv[3];
        int fd = open(path, O_RDONLY); struct stat st;
        if (fd < 0 || fstat(fd, &st)) { write(c, "HTTP/1.0 404 Not Found\r\n\r\n", 26); close(c); _exit(0); }
        off_t start = 0, end = st.st_size - 1; int partial = 0;
        char *r = strstr(req, "Range: bytes=");
        if (r) { long long a0 = -1, b0 = -1; sscanf(r + 13, "%lld-%lld", &a0, &b0);
                 if (a0 >= 0 && a0 < st.st_size) { start = a0; if (b0 >= a0 && b0 < st.st_size) end = b0; partial = 1; } }
        char hdr[512]; int h = snprintf(hdr, sizeof hdr,
            "HTTP/1.0 %s\r\nContent-Type: %s\r\nAccept-Ranges: bytes\r\nContent-Length: %lld\r\n%s%s%lld-%lld/%lld\r\nCache-Control: no-store\r\n\r\n",
            partial ? "206 Partial Content" : "200 OK", page ? "text/html" : "video/mp4", (long long)(end - start + 1),
            partial ? "" : "X-", "Content-Range: bytes ", (long long)start, (long long)end, (long long)st.st_size);
        write(c, hdr, h);
        off_t off = start; size_t left = end - start + 1;
        while (left) { ssize_t k = sendfile(c, fd, &off, left > 1 << 20 ? 1 << 20 : left); if (k <= 0) break; left -= k; }
        close(fd); close(c);
        _exit(0);
    }
    return 0;
}
