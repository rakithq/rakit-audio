/* The host program of the foreign build: it checks that the library has the
 * build options of the user config file. */
#include "rakit_audio.h"

#include <stdio.h>

int main(void) {
    const uint32_t options = rkau_get_build_options();
    printf("build options: 0x%08x\n", (unsigned)options);
    if (options != RAKIT_EXPECTED_BUILD_OPTIONS) {
        fprintf(stderr, "expected the build options 0x%08x\n",
                (unsigned)RAKIT_EXPECTED_BUILD_OPTIONS);
        return 1;
    }
    return 0;
}
