#include <npk/panic.h>
#include <npk/string.h>
#include <npk/timer.h>
#include <stdint.h>

uint32_t sys_now(void) {
    return (uint32_t)(timer_monotonic_ns() / 1000000ULL);
}

uint32_t npk_lwip_rand(void) {
    uint64_t value = timer_monotonic_ns() ^ (timer_ticks() * 0x9e3779b97f4a7c15ULL);
    value ^= value >> 12;
    value ^= value << 25;
    value ^= value >> 27;
    return (uint32_t)(value * 0x2545f4914f6cdd1dULL);
}

void npk_lwip_assert(const char *message, const char *file, int line) {
    (void)file;
    (void)line;
    panic(message ? message : "lwIP assertion failed");
}

char *strstr(const char *haystack, const char *needle) {
    if (!haystack || !needle) return NULL;
    size_t needle_length = strlen(needle);
    if (needle_length == 0) return (char *)haystack;
    for (const char *start = haystack; *start; ++start)
        if (strncmp(start, needle, needle_length) == 0) return (char *)start;
    return NULL;
}

int atoi(const char *text) {
    if (!text) return 0;
    while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r') ++text;
    bool negative = false;
    if (*text == '+' || *text == '-') {
        negative = *text == '-';
        ++text;
    }
    int value = 0;
    while (*text >= '0' && *text <= '9') {
        int digit = *text++ - '0';
        if (value > (INT32_MAX - digit) / 10) return negative ? INT32_MIN : INT32_MAX;
        value = value * 10 + digit;
    }
    return negative ? -value : value;
}
