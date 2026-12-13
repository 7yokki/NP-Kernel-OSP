#include <sys/socket.h>
#include <npk_runtime.h>

int socket(int domain, int type, int protocol) {
    return (int)npk_errno_result(npk_syscall6(41, domain, type, protocol, 0, 0, 0));
}
int connect(int fd, const struct sockaddr *address, unsigned int address_length) {
    return (int)npk_errno_result(npk_syscall6(42, fd, (long)address, address_length, 0, 0, 0));
}
ssize_t sendto(int fd, const void *buffer, size_t length, int flags,
               const struct sockaddr *destination, unsigned int destination_length) {
    return (ssize_t)npk_errno_result(npk_syscall6(44, fd, (long)buffer, (long)length,
                                                   flags, (long)destination, destination_length));
}
ssize_t send(int fd, const void *buffer, size_t length, int flags) {
    return sendto(fd, buffer, length, flags, 0, 0);
}
ssize_t recvfrom(int fd, void *buffer, size_t length, int flags,
                 struct sockaddr *source, unsigned int *source_length) {
    return (ssize_t)npk_errno_result(npk_syscall6(45, fd, (long)buffer, (long)length,
                                                   flags, (long)source, (long)source_length));
}
ssize_t recv(int fd, void *buffer, size_t length, int flags) {
    return recvfrom(fd, buffer, length, flags, 0, 0);
}
int setsockopt(int fd, int level, int option, const void *value, unsigned int value_length) {
    return (int)npk_errno_result(npk_syscall6(54, fd, level, option,
                                              (long)value, value_length, 0));
}
int getsockopt(int fd, int level, int option, void *value, unsigned int *value_length) {
    return (int)npk_errno_result(npk_syscall6(55, fd, level, option,
                                              (long)value, (long)value_length, 0));
}
unsigned short htons(unsigned short value) { return (unsigned short)((value << 8) | (value >> 8)); }
unsigned short ntohs(unsigned short value) { return htons(value); }
unsigned int htonl(unsigned int value) {
    return ((value & 0x000000ffU) << 24) | ((value & 0x0000ff00U) << 8) |
           ((value & 0x00ff0000U) >> 8) | ((value & 0xff000000U) >> 24);
}
unsigned int ntohl(unsigned int value) { return htonl(value); }
