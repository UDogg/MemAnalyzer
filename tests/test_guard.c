/* Run with MEMANALYZER_GUARD=1. Expected: three USE_AFTER_FREE
 * findings (read, write, realloc), and the program carries on. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    char* volatile reader = malloc(32);
    strcpy(reader, "secret");
    free(reader);
    char seen = reader[2];                      /* read after free  */

    char* volatile writer = malloc(32);
    free(writer);
    writer[5] = 'x';                            /* write after free */

    char* volatile gone = malloc(32);
    free(gone);
    char* again = realloc(gone, 64);            /* realloc of freed */

    if (again) return 1;
    printf("survived, read 0x%02x\n", (unsigned char)seen);
    return 0;
}
