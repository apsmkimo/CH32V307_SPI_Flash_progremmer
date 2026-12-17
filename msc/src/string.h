/* Minimal string.h shim for freestanding clang build (impl in main.c) */
#ifndef _STRING_H_SHIM
#define _STRING_H_SHIM
#include <stddef.h>
void *memmove(void *d, const void *s, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int v, size_t n);
int memcmp(const void *a, const void *b, size_t n);
int strcmp(const char *a, const char *b);
char *strcpy(char *d, const char *s);
#endif
