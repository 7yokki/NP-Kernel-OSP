#ifndef NPK_LWIP_ARCH_CC_H
#define NPK_LWIP_ARCH_CC_H

#include <npk/types.h>
#include <stdint.h>
#include <stddef.h>

#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN 4321
#define BYTE_ORDER LITTLE_ENDIAN
#define LWIP_PLATFORM_DIAG(message) do { (void)sizeof(message); } while (0)
#define LWIP_PLATFORM_ASSERT(message) npk_lwip_assert((message), __FILE__, __LINE__)
#define LWIP_NO_STDINT_H 0
#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_LIMITS_H 1
#define LWIP_NO_UNISTD_H 1
#define LWIP_NO_CTYPE_H 1
#define INT_MAX 2147483647
#define SSIZE_MAX INT64_MAX
#define LWIP_TIMEVAL_PRIVATE 1
#define LWIP_CHKSUM_ALGORITHM 3

uint32_t npk_lwip_rand(void);
void npk_lwip_assert(const char *message, const char *file, int line);

#endif
