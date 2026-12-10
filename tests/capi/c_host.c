/* A minimal host written in C. */
#include "rakit_audio.h"

#include <stdio.h>

int main(void) {
    if (rkau_get_version() != RKAU_VERSION) {
        fprintf(stderr, "library version does not match header version\n");
        return 1;
    }
    return 0;
}
