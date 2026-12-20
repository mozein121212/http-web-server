#ifndef SERVER_H
#define SERVER_H

#include <stdint.h>

#define MAX_CLIENTS 128

int run_server(uint16_t port);

#endif
