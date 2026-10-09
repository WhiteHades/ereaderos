#include "ereaderos.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(void)
{
    struct utsname platform;
    long page_size;

    if (uname(&platform) != 0) {
        fputs("Unable to read the platform information.\n", stderr);
        return EXIT_FAILURE;
    }

    page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        fputs("Unable to read the memory page size.\n", stderr);
        return EXIT_FAILURE;
    }

    printf("%s development snapshot\n", EREADEROS_NAME);
    printf("Planned alpha release: v%s\n", EREADEROS_ALPHA_TARGET);
    printf("Operating system: %s\n", platform.sysname);
    printf("CPU architecture: %s\n", platform.machine);
    printf("Memory page size: %ld bytes\n", page_size);

    return EXIT_SUCCESS;
}
