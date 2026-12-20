#include "server.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    unsigned long port = 8080;

    if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '9') {
        char *end;
        errno = 0;
        port = strtoul(argv[1], &end, 10);
        if (errno != 0 || *end != '\0')
            port = 0;
    } else if (argc != 1) {
        port = 0;
    }

    if (port == 0 || port > UINT16_MAX) {
        fprintf(stderr, "Usage: %s [port 1-65535]\n", argv[0]);
        return EXIT_FAILURE;
    }

    return run_server((uint16_t)port) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
