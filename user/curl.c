#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <stdint.h>

#define HOST_MAX 254U
#define PATH_MAX_CURL 1024U
#define REQ_MAX 1280U
#define RESP_MAX (16U * 1024U)

static int fail(const char *message) {
    static const char prefix[] = "curl: ";
    static const char newline[] = "\n";
    (void)write(2, prefix, sizeof(prefix) - 1);
    (void)write(2, message, strlen(message));
    (void)write(2, newline, 1);
    return 1;
}
static int decimal_port(const char *s, const char *end, unsigned int *out) {
    unsigned int n = 0;
    if (!*s) return 0;
    for (; s < end; ++s) {
        unsigned int d;
        if (*s < '0' || *s > '9') return 0;
        d = (unsigned int)(*s - '0');
        if (n > (65535U - d) / 10U) return 0;
        n = n * 10U + d;
    }
    if (!n) return 0;
    *out = n; return 1;
}
int main(int argc, char **argv) {
    char host[HOST_MAX], path[PATH_MAX_CURL], request[REQ_MAX], response[RESP_MAX];
    char receive_chunk[2048];
    const char *url, *authority, *path_start, *colon = 0;
    unsigned int port = 80, host_len = 0;
    int fd = -1;
    size_t req_len, sent = 0, received = 0;
    struct hostent *he;
    struct sockaddr_in addr;
    if (argc != 2) return fail("kullanim: curl http://host[:port][/path]");
    url = argv[1];
    if (!strncmp(url, "https://", 8)) return fail("HTTPS/TLS desteklenmiyor; yalnizca acik HTTP kullanin");
    if (strncmp(url, "http://", 7)) return fail("desteklenmeyen veya hatali URL semasi (yalnizca http://)");
    authority = url + 7;
    path_start = authority;
    while (*path_start && *path_start != '/') {
        if (*path_start == '\r' || *path_start == '\n' || *path_start == '?' || *path_start == '#')
            return fail("hatali URL authority");
        if (*path_start == ':') { if (colon) return fail("hatali port"); colon = path_start; }
        ++path_start;
    }
    const char *host_end = colon ? colon : path_start;
    host_len = (unsigned int)(host_end - authority);
    if (!host_len || host_len >= sizeof(host)) return fail("host bos veya cok uzun");
    for (unsigned int i = 0; i < host_len; ++i) {
        unsigned char c = (unsigned char)authority[i];
        if (!( (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '.' || c == '-')) return fail("desteklenmeyen host bicimi");
        host[i] = (char)c;
    }
    host[host_len] = 0;
    if (colon && !decimal_port(colon + 1, path_start, &port)) return fail("gecersiz port");
    size_t path_len = strlen(path_start);
    if (path_len == 0) { path[0] = '/'; path[1] = 0; }
    else {
        if (path_len >= sizeof(path)) return fail("path cok uzun");
        for (size_t i = 0; i < path_len; ++i) {
            if (path_start[i] == '\r' || path_start[i] == '\n' || path_start[i] == '#') return fail("hatali path");
            path[i] = path_start[i];
        }
        path[path_len] = 0;
    }
    int formatted = snprintf(request, sizeof(request), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    if (formatted < 0 || (size_t)formatted >= sizeof(request)) return fail("HTTP istegi cok uzun");
    req_len = (size_t)formatted;
    he = gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET || he->h_length != 4 || !he->h_addr_list || !he->h_addr_list[0]) return fail("DNS cozumlemesi basarisiz");
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return fail("TCP socket acilamadi");
    memset(&addr, 0, sizeof(addr)); addr.sin_family = AF_INET; addr.sin_port = htons((unsigned short)port);
    memcpy(&addr.sin_addr.s_addr, he->h_addr_list[0], 4);
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return fail("HTTP sunucusuna baglanilamadi"); }
    while (sent < req_len) {
        ssize_t n = send(fd, request + sent, req_len - sent, 0);
        if (n <= 0 || (size_t)n > req_len - sent) { close(fd); return fail("HTTP istegi gonderilemedi"); }
        sent += (size_t)n;
    }
    for (;;) {
        if (received == sizeof(response)) { close(fd); return fail("HTTP yaniti 16 KiB sinirini asti"); }
        size_t capacity = sizeof(response) - received;
        if (capacity > sizeof(receive_chunk)) capacity = sizeof(receive_chunk);
        ssize_t n = recv(fd, receive_chunk, capacity, 0);
        if (n < 0) { close(fd); return fail("HTTP yaniti okunamadi"); }
        if (n == 0) break;
        if ((size_t)n > capacity || (size_t)n > sizeof(response) - received) {
            close(fd); return fail("gecersiz recv boyutu");
        }
        memcpy(response + received, receive_chunk, (size_t)n);
        received += (size_t)n;
    }
    close(fd);
    size_t header_end = 0;
    if (received < 13 || memcmp(response, "HTTP/1.", 7) != 0 ||
        (response[7] != '0' && response[7] != '1') || response[8] != ' ' ||
        response[9] < '1' || response[9] > '5' ||
        response[10] < '0' || response[10] > '9' ||
        response[11] < '0' || response[11] > '9' || response[12] != ' ')
        return fail("gecersiz HTTP yaniti");
    for (size_t i = 0; i + 3 < received; ++i) {
        if (response[i] == '\r' && response[i + 1] == '\n' &&
            response[i + 2] == '\r' && response[i + 3] == '\n') {
            header_end = i + 4;
            break;
        }
    }
    if (!header_end) return fail("HTTP header sonlandiricisi eksik");
    size_t written = 0;
    while (written < received) {
        ssize_t n = write(1, response + written, received - written);
        if (n <= 0 || (size_t)n > received - written) return fail("stdout yazma hatasi");
        written += (size_t)n;
    }
    return 0;
}
