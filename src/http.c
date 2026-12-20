#include "http.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    MAX_HEADERS = 8192,
    MAX_PATH = 2048,
    READ_TIMEOUT_MS = 3000,
    WRITE_TIMEOUT_MS = 5000
};

static int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool wait_socket(int fd, short events, int64_t deadline)
{
    struct pollfd socket = { .fd = fd, .events = events };

    for (;;) {
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline)
            return false;
        int ready = poll(&socket, 1, (int)(deadline - now));
        if (ready >= 0)
            return ready > 0;
        if (errno != EINTR)
            return false;
    }
}

static int read_headers(int fd, char buffer[static MAX_HEADERS + 1])
{
    int64_t start = monotonic_ms();
    if (start < 0)
        return 500;

    int64_t deadline = start + READ_TIMEOUT_MS;
    size_t used = 0;
    /* Keep the last three bytes in play in case CRLF CRLF spans two reads. */
    size_t scan = 0;

    while (used < MAX_HEADERS && wait_socket(fd, POLLIN, deadline)) {
        ssize_t received = recv(fd, buffer + used, MAX_HEADERS - used, MSG_DONTWAIT);
        if (received < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (received < 0)
            return 0;
        if (received == 0)
            return used == 0 ? 0 : 400;

        used += (size_t)received;
        while (scan + 4 <= used) {
            if (memcmp(buffer + scan, "\r\n\r\n", 4) == 0) {
                if (memchr(buffer, '\0', scan + 4) != NULL)
                    return 400;
                buffer[scan + 4] = '\0';
                return 200;
            }
            scan++;
        }
    }
    return 400;
}

static bool is_token(unsigned char byte)
{
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
           (byte >= '0' && byte <= '9') ||
           byte == 0x60 || (byte != '\0' && strchr("!#$%&'*+-.^_|~", byte) != NULL);
}

static int hex_value(unsigned char byte)
{
    if (byte >= '0' && byte <= '9')
        return byte - '0';
    if (byte >= 'A' && byte <= 'F')
        return byte - 'A' + 10;
    if (byte >= 'a' && byte <= 'f')
        return byte - 'a' + 10;
    return -1;
}

static int decode_path(const char *target, char path[static MAX_PATH + 1])
{
    if (target[0] != '/' || strlen(target) > MAX_PATH)
        return 400;
    for (const unsigned char *byte = (const unsigned char *)target; *byte; byte++) {
        if (*byte < 0x21 || *byte > 0x7e || *byte == '#')
            return 400;
    }

    const char *source = target + 1;
    char *dest = path;
    char *segment = dest;
    for (; *source != '\0' && *source != '?'; source++) {
        unsigned char byte = (unsigned char)*source;
        if (byte == '%') {
            if (source[1] == '\0' || source[2] == '\0')
                return 400;
            int high = hex_value((unsigned char)source[1]);
            int low = hex_value((unsigned char)source[2]);
            if (high < 0 || low < 0)
                return 400;
            byte = (unsigned char)(high * 16 + low);
            source += 2;
            if (byte == '/')
                return 403;
        }

        if (byte == '\\')
            return 403;
        if (byte < 0x20 || byte == 0x7f)
            return 400;
        if (byte == '/') {
            if (dest == segment)
                return 403;
            *dest = '\0';
            if (strcmp(segment, ".") == 0 || strcmp(segment, "..") == 0)
                return 403;
            *dest++ = '/';
            segment = dest;
            continue;
        }
        *dest++ = (char)byte;
    }
    *dest = '\0';

    if (dest == path)
        strcpy(path, "index.html");
    else if (dest == segment || strcmp(segment, ".") == 0 ||
             strcmp(segment, "..") == 0)
        return 403;
    return 200;
}

static bool valid_headers(char *line, bool needs_host, bool *has_body)
{
    bool host_seen = false;
    bool length_seen = false;

    while (strcmp(line, "\r\n") != 0) {
        char *end = strstr(line, "\r\n");
        if (end == NULL)
            return false;
        *end = '\0';
        char *value = strchr(line, ':');
        if (value == NULL || value == line)
            return false;
        for (const char *name = line; name < value; name++) {
            if (!is_token((unsigned char)*name))
                return false;
        }
        *value++ = '\0';

        while (*value == ' ' || *value == '\t')
            value++;
        for (char *byte = value; *byte != '\0'; byte++) {
            unsigned char character = (unsigned char)*byte;
            if ((character < 0x20 && character != '\t') || character == 0x7f)
                return false;
        }
        char *last = end;
        while (last > value && (last[-1] == ' ' || last[-1] == '\t'))
            *--last = '\0';

        if (strcasecmp(line, "Host") == 0) {
            if (host_seen || *value == '\0' || strpbrk(value, " \t,") != NULL)
                return false;
            host_seen = true;
        } else if (strcasecmp(line, "Content-Length") == 0) {
            if (length_seen || *value == '\0' || value[strspn(value, "0123456789")] != '\0')
                return false;
            length_seen = true;
            *has_body = value[strspn(value, "0")] != '\0';
        } else if (strcasecmp(line, "Transfer-Encoding") == 0) {
            return false;
        }

        line = end + 2;
    }
    return host_seen || !needs_host;
}

static int parse_request(char *buffer, char path[static MAX_PATH + 1],
                         struct http_result *result, bool *head)
{
    char *line_end = strstr(buffer, "\r\n");
    if (line_end == NULL)
        return 400;
    *line_end = '\0';

    char *target = strchr(buffer, ' ');
    if (target == NULL || target == buffer)
        return 400;
    *target++ = '\0';
    for (const char *byte = buffer; *byte; byte++) {
        if (!is_token((unsigned char)*byte))
            return 400;
    }
    *head = strcmp(buffer, "HEAD") == 0;
    snprintf(result->method, sizeof(result->method), "%.*s", (int)sizeof(result->method) - 1, buffer);

    char *version = strchr(target, ' ');
    if (version == NULL || version == target)
        return 400;
    *version++ = '\0';
    bool http11 = strcmp(version, "HTTP/1.1") == 0;
    if (!http11 && strcmp(version, "HTTP/1.0") != 0)
        return 400;
    bool has_body = false;
    if (!valid_headers(line_end + 2, http11, &has_body))
        return 400;

    int status = decode_path(target, path);
    if (status != 400)
        snprintf(result->target, sizeof(result->target), "%.*s", (int)sizeof(result->target) - 1, target);
    if (status != 200)
        return status;
    if (strcmp(buffer, "GET") != 0)
        return 405;
    return has_body ? 400 : 200;
}

static const char *content_type(const char *path)
{
    static const struct {
        const char *extension;
        const char *type;
    } types[] = {
        { ".html", "text/html; charset=utf-8" },
        { ".css", "text/css; charset=utf-8" },
        { ".js", "text/javascript; charset=utf-8" },
        { ".png", "image/png" },
        { ".jpg", "image/jpeg" },
        { ".jpeg", "image/jpeg" },
        { ".gif", "image/gif" },
        { ".svg", "image/svg+xml" },
        { ".ico", "image/x-icon" }
    };
    const char *extension = strrchr(path, '.');
    if (extension != NULL) {
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
            if (strcasecmp(extension, types[i].extension) == 0)
                return types[i].type;
        }
    }
    return "application/octet-stream";
}

static int file_error(int error)
{
    switch (error) {
    case ENOENT:
    case ENAMETOOLONG:
        return 404;
    case EACCES:
    case EPERM:
    case ELOOP:
    case ENOTDIR:
    case ENXIO:
    case ENODEV:
        return 403;
    default:
        return 500;
    }
}

static int open_public_file(int root, char *path, off_t *size, int *status)
{
    int directory = root;

    /* Open one directory at a time so O_NOFOLLOW checks the whole path. */
    for (char *slash = strchr(path, '/'); slash != NULL; slash = strchr(path, '/')) {
        *slash = '\0';
        int next = openat(directory, path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int error = errno;
        if (directory != root)
            close(directory);
        if (next < 0) {
            *status = file_error(error);
            return -1;
        }
        directory = next;
        path = slash + 1;
    }

    /* O_NONBLOCK lets fstat reject special files without waiting on a FIFO. */
    int fd = openat(directory, path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    int error = errno;
    if (directory != root)
        close(directory);
    if (fd < 0) {
        *status = file_error(error);
        return -1;
    }

    struct stat info;
    if (fstat(fd, &info) < 0)
        *status = 500;
    else if (!S_ISREG(info.st_mode) || info.st_size < 0)
        *status = 403;
    else {
        *size = info.st_size;
        *status = 200;
        return fd;
    }
    close(fd);
    return -1;
}

static bool send_all(int fd, const void *data, size_t size, int64_t deadline)
{
    const char *bytes = data;

    while (size != 0 && wait_socket(fd, POLLOUT, deadline)) {
        ssize_t sent = send(fd, bytes, size, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (sent <= 0)
            return false;
        bytes += sent;
        size -= (size_t)sent;
    }
    return size == 0;
}

static bool send_file(int client, int file, off_t remaining, int64_t deadline)
{
    char chunk[16384];
    while (remaining > 0) {
        size_t size = remaining < (off_t)sizeof(chunk) ? (size_t)remaining : sizeof(chunk);
        ssize_t count = read(file, chunk, size);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0 || !send_all(client, chunk, (size_t)count, deadline))
            return false;
        remaining -= count;
    }
    return true;
}

static const char *status_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 503: return "Service Unavailable";
    default:  return "Internal Server Error";
    }
}

bool http_send_overloaded(int client)
{
    static const char response[] =
        "HTTP/1.1 503 Service Unavailable\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: 20\r\nConnection: close\r\n\r\nService Unavailable\n";

    /* The accept loop must stay responsive even if an excess client never reads. */
    return send(client, response, sizeof(response) - 1, MSG_DONTWAIT | MSG_NOSIGNAL)
           == (ssize_t)(sizeof(response) - 1);
}

struct http_result http_serve(int client, int public_dir)
{
    char request[MAX_HEADERS + 1];
    char path[MAX_PATH + 1];
    bool head = false;
    struct http_result result = { .method = "-", .target = "-" };

    result.status = read_headers(client, request);
    if (result.status == 0)
        return result;
    if (result.status == 200)
        result.status = parse_request(request, path, &result, &head);

    off_t file_size = 0;
    int file = -1;
    const char *type = "text/plain; charset=utf-8";

    if (result.status == 200) {
        type = content_type(path);
        file = open_public_file(public_dir, path, &file_size, &result.status);
    }
    if (result.status == 404) {
        char error_page[] = "404.html";
        int error_page_status;
        file = open_public_file(public_dir, error_page, &file_size, &error_page_status);
        if (file >= 0)
            type = content_type(error_page);
    }

    const char *reason = status_reason(result.status);
    char body[80];
    int body_size = snprintf(body, sizeof(body), "%d %s\n", result.status, reason);
    if (file < 0)
        type = "text/plain; charset=utf-8";

    char headers[256];
    int length = snprintf(headers, sizeof(headers),
                          "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
                          "Content-Length: %jd\r\nConnection: close\r\n%s\r\n",
                          result.status, reason, type,
                          file < 0 ? (intmax_t)body_size : (intmax_t)file_size,
                          result.status == 405 ? "Allow: GET\r\n" : "");

    int64_t start = monotonic_ms();
    if (start >= 0 && body_size > 0 && (size_t)body_size < sizeof(body) &&
        length > 0 && (size_t)length < sizeof(headers)) {
        int64_t deadline = start + WRITE_TIMEOUT_MS;
        result.sent = send_all(client, headers, (size_t)length, deadline);
        if (result.sent && !head) {
            if (file >= 0)
                result.sent = send_file(client, file, file_size, deadline);
            else
                result.sent = send_all(client, body, (size_t)body_size, deadline);
        }
    }
    if (file >= 0)
        close(file);
    return result;
}
