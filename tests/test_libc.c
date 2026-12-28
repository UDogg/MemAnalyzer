/* libc paths that reallocate behind your back, or trip up a profiler.
 * Exits non-zero on failure; also built with -O2 on purpose. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
                                  return 1; } } while (0)

static void* at_exit_block;

/* Freed by a destructor: must not be reported as a leak. */
__attribute__((destructor))
static void release_at_exit(void) { free(at_exit_block); }

int main(void) {
    /* getline and getdelim growing a tracked buffer */
    char text[600];
    memset(text, 'a', sizeof(text));
    text[500] = '\n';
    text[550] = ';';
    FILE* f = fmemopen(text, sizeof(text), "r");
    size_t n = 4;
    char* line = malloc(n);
    CHECK(getline(&line, &n, f) == 501 && strlen(line) == 501);
    CHECK(getdelim(&line, &n, ';', f) == 50);
    CHECK(getline(&line, &n, f) == 49);
    CHECK(getline(&line, &n, f) == -1);
    fclose(f);
    free(line);

    int* v = malloc(4 * sizeof(int));
    v[3] = 7;
    v = reallocarray(v, 100, sizeof(int));
    CHECK(v && v[3] == 7);
    free(v);

    /* a forked child must not write into the parent's trace */
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) { free(malloc(8)); exit(0); }
    int status;
    CHECK(waitpid(child, &status, 0) == child && status == 0);

    at_exit_block = malloc(100);
    return 0;
}
