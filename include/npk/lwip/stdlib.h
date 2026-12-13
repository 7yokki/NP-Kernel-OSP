#ifndef NPK_LWIP_STDLIB_H
#define NPK_LWIP_STDLIB_H

#include <stddef.h>

void *malloc(size_t size);
void free(void *pointer);
int atoi(const char *text);

#endif
