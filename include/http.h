#ifndef HTTP_H
#define HTTP_H

#include <stdbool.h>

struct http_result {
    int status;
    bool sent;
    char method[32];
    char target[256];
};

struct http_result http_serve(int client, int public_dir);
bool http_send_overloaded(int client);

#endif
