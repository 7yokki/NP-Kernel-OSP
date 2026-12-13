#include <netdb.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <npk_runtime.h>

static struct hostent host;
static char *aliases[1];
static char *addresses[2];
static unsigned char address_bytes[4];
int h_errno;

static unsigned short get16(const unsigned char *p) { return (unsigned short)((p[0] << 8) | p[1]); }
struct hostent *gethostbyname(const char *name) {
    static unsigned char packet[512];
    static unsigned char answer[512];
    unsigned int n = 0;
    int fd;
    struct sockaddr_in server;
    if (!name || !*name || strlen(name) > 253) { h_errno = NO_RECOVERY; return 0; }
    memset(packet, 0, sizeof(packet));
    packet[0] = 0x4e; packet[1] = 0x50; packet[2] = 1; packet[5] = 1;
    const char *p = name;
    while (*p) {
        const char *end = p;
        while (*end && *end != '.') ++end;
        unsigned int length = (unsigned int)(end - p);
        if (!length || length > 63 || n + length + 1 >= 260) { h_errno = NO_RECOVERY; return 0; }
        packet[12 + n++] = (unsigned char)length;
        for (unsigned int i = 0; i < length; ++i) packet[12 + n++] = (unsigned char)p[i];
        p = *end ? end + 1 : end;
    }
    packet[12 + n++] = 0; packet[12 + n++] = 0; packet[12 + n++] = 1;
    packet[12 + n++] = 0; packet[12 + n++] = 1;
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, IPPROTO_UDP);
    if (fd < 0) { h_errno = TRY_AGAIN; return 0; }
    memset(&server, 0, sizeof(server)); server.sin_family = AF_INET;
    server.sin_port = htons(53); server.sin_addr.s_addr = htonl(0x08080808U);
    if (sendto(fd, packet, 12 + n, 0, (const struct sockaddr *)&server, sizeof(server)) < 0) {
        close(fd); h_errno = TRY_AGAIN; return 0;
    }
    long got = -1;
    for (unsigned int tries = 0; tries < 1000; ++tries) {
        got = recvfrom(fd, answer, sizeof(answer), 0, 0, 0);
        if (got >= 0 || errno != EAGAIN) break;
        (void)npk_syscall6(NPK_USER_SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
    }
    close(fd);
    if (got < 12 || answer[0] != 0x4e || answer[1] != 0x50 || (answer[3] & 15) != 0) {
        h_errno = HOST_NOT_FOUND; return 0;
    }
    unsigned int questions = get16(answer + 4), answers_count = get16(answer + 6);
    unsigned int off = 12;
    for (unsigned int q = 0; q < questions && q < 16; ++q) {
        while (off < (unsigned int)got && answer[off]) {
            if (answer[off] & 0xc0) { off += 2; break; }
            unsigned int sz = answer[off++]; if (sz > (unsigned int)got - off) { h_errno = NO_RECOVERY; return 0; } off += sz;
        }
        if (off >= (unsigned int)got) { h_errno = NO_RECOVERY; return 0; }
        if (answer[off] == 0) ++off;
        if (off + 4 > (unsigned int)got) { h_errno = NO_RECOVERY; return 0; }
        off += 4;
    }
    for (unsigned int a = 0; a < answers_count && a < 32; ++a) {
        if (off + 2 > (unsigned int)got) break;
        if ((answer[off] & 0xc0) == 0xc0) off += 2;
        else {
            while (off < (unsigned int)got && answer[off]) { unsigned int sz=answer[off++]; if(sz>(unsigned int)got-off) goto bad; off+=sz; }
            if (off >= (unsigned int)got) goto bad;
            ++off;
        }
        if (off + 10 > (unsigned int)got) goto bad;
        unsigned short type=get16(answer+off), cls=get16(answer+off+2), rdlen=get16(answer+off+8); off+=10;
        if (rdlen > (unsigned int)got - off) goto bad;
        if (type == 1 && cls == 1 && rdlen == 4) {
            memcpy(address_bytes, answer + off, 4); addresses[0]=(char *)address_bytes; addresses[1]=0;
            aliases[0]=0; host.h_name=(char *)name; host.h_aliases=aliases; host.h_addrtype=AF_INET; host.h_length=4; host.h_addr_list=addresses;
            h_errno=0; return &host;
        }
        off += rdlen;
    }
    h_errno = HOST_NOT_FOUND; return 0;
bad:
    h_errno = NO_RECOVERY; return 0;
}
