/* Minimal string.h shim for freestanding clang build (impl in main.c) */
#ifndef _STRING_H_SHIM
#define _STRING_H_SHIM
#include <stddef.h>
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int v, size_t n);
#endif
