/* A stand-in for a prebuilt library: compiled without the engine. */
#include <stdlib.h>
#include <string.h>

char* lib_make(const char* s)          { char* p = malloc(strlen(s) + 1); return strcpy(p, s); }
char* lib_grow(char* p, size_t n)      { return realloc(p, n); }
void  lib_free(void* p)                { free(p); }
void  lib_leak(void)                   { (void)!malloc(77); }
void* lib_aligned(size_t a, size_t n)  { void* p; return posix_memalign(&p, a, n) ? NULL : p; }
