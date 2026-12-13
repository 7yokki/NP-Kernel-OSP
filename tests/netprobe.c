#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <npk_runtime.h>

int main(void) {
    /* User init runs before the network worker's first DHCP exchange. Yield a
     * bounded number of times so this probe exercises the normal socket path
     * after the interface has had time to acquire its lease. */
    for (unsigned int i = 0; i < 1000; ++i)
        (void)npk_syscall6(NPK_USER_SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
    struct hostent *resolved = gethostbyname("example.com");
    if (!resolved || resolved->h_addrtype != AF_INET || resolved->h_length != 4) {
        puts("NETPROBE_FAIL:DNS"); return 1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { puts("NETPROBE_FAIL:SOCKET"); return 2; }
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer)); peer.sin_family = AF_INET;
    peer.sin_port = htons(80); memcpy(&peer.sin_addr.s_addr, resolved->h_addr, 4);
    if (connect(fd, (const struct sockaddr *)&peer, sizeof(peer)) < 0) {
        close(fd); puts("NETPROBE_FAIL:CONNECT"); return 3;
    }
    static const char request[] = "GET / HTTP/1.0\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    size_t sent = 0;
    while (sent < sizeof(request) - 1) {
        ssize_t n = write(fd, request + sent, sizeof(request) - 1 - sent);
        if (n <= 0) { close(fd); puts("NETPROBE_FAIL:SEND"); return 4; }
        sent += (size_t)n;
    }
    char response[1024]; size_t used = 0;
    while (used < sizeof(response) - 1) {
        ssize_t n = read(fd, response + used, sizeof(response) - 1 - used);
        if (n < 0) { close(fd); puts("NETPROBE_FAIL:RECV"); return 5; }
        if (n == 0) break;
        used += (size_t)n;
        if (memchr(response, '\n', used)) break;
    }
    close(fd); response[used] = 0;
    if (used < 12 || memcmp(response, "HTTP/1.1 200", 12) != 0) {
        puts("NETPROBE_FAIL:HTTP"); return 6;
    }
    puts("NETPROBE_SUCCESS:HTTP/1.1 200");
    return 0;
}
