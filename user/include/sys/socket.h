#ifndef NPK_USER_SYS_SOCKET_H
#define NPK_USER_SYS_SOCKET_H
#include <stddef.h>
#include <sys/types.h>

#define AF_UNSPEC 0
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_NONBLOCK 0x800
#define SOCK_CLOEXEC 0x80000
#define IPPROTO_IP 0
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define MSG_OOB 0x01
#define MSG_PEEK 0x02
#define MSG_DONTROUTE 0x04
#define MSG_WAITALL 0x100
#define SOL_SOCKET 1
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21

struct sockaddr { unsigned short sa_family; char sa_data[14]; };
struct in_addr { unsigned int s_addr; };
struct sockaddr_in {
    unsigned short sin_family;
    unsigned short sin_port;
    struct in_addr sin_addr;
    unsigned char sin_zero[8];
};

int socket(int domain, int type, int protocol);
int connect(int fd, const struct sockaddr *address, unsigned int address_length);
ssize_t send(int fd, const void *buffer, size_t length, int flags);
ssize_t sendto(int fd, const void *buffer, size_t length, int flags,
               const struct sockaddr *destination, unsigned int destination_length);
ssize_t recv(int fd, void *buffer, size_t length, int flags);
ssize_t recvfrom(int fd, void *buffer, size_t length, int flags,
                 struct sockaddr *source, unsigned int *source_length);
int setsockopt(int fd, int level, int option, const void *value, unsigned int value_length);
int getsockopt(int fd, int level, int option, void *value, unsigned int *value_length);
unsigned short htons(unsigned short value);
unsigned short ntohs(unsigned short value);
unsigned int htonl(unsigned int value);
unsigned int ntohl(unsigned int value);
#endif
