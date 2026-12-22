/* Dies mid-run; the trace so far must still be readable. */
#include <stdlib.h>

int main(void) {
    for (int i = 0; i < 10; i++) free(malloc(8));
    abort();
}
