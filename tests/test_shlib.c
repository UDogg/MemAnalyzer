/* Memory crossing a shared-library boundary, both ways.
 * Expected: exactly one leak (lib_leak), no other findings. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char* lib_make(const char* s);
char* lib_grow(char* p, size_t n);
void  lib_free(void* p);
void  lib_leak(void);
void* lib_aligned(size_t a, size_t n);

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
                                  return 1; } } while (0)

int main(void) {
    char* a = lib_make("made by the library");
    free(a);                                    /* we free theirs        */

    char* b = malloc(8);
    strcpy(b, "ours");
    b = lib_grow(b, 500);                       /* they realloc ours     */
    CHECK(b && !strcmp(b, "ours"));
    lib_free(b);                                /* they free ours        */

    void* c = lib_aligned(256, 100);
    CHECK(c && ((uintptr_t)c & 255) == 0);
    memset(c, 1, 100);
    free(c);

    lib_leak();
    printf("library memory handled\n");         /* stdio's buffer: no leak */
    return 0;
}
