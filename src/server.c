#include "server.h"
#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct server {
    int public_dir;
    unsigned active;
    pthread_mutex_t lock;
    pthread_cond_t drained;
};

struct client {
    struct server *server;
    int fd;
    char ip[INET_ADDRSTRLEN];
};

static volatile sig_atomic_t stopping;

static void stop_server(int signum)
{
    (void)signum;
    stopping = 1;
}

static void log_client(const char *ip, const char *event, unsigned active,
                       const struct http_result *result)
{
    char timestamp[20] = "time unavailable";
    time_t now = time(NULL);
    struct tm local;
    if (now != (time_t)-1 && localtime_r(&now, &local) != NULL)
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local);
    if (result != NULL && result->status != 0) {
        printf("[%s] %s %s %s %s %d%s active=%u\n", timestamp, ip, event,
               result->method, result->target, result->status,
               result->sent ? "" : " (response interrupted)", active);
    } else {
        printf("[%s] %s %s active=%u\n", timestamp, ip, event, active);
    }
    fflush(stdout);
}

static void *serve_client(void *arg)
{
    struct client *client = arg;
    struct server *server = client->server;
    struct http_result result = http_serve(client->fd, server->public_dir);

    close(client->fd);
    pthread_mutex_lock(&server->lock);
    if (result.status != 0)
        log_client(client->ip, "request", server->active, &result);
    server->active--;
    log_client(client->ip, "disconnected", server->active, NULL);
    free(client);
    if (server->active == 0)
        pthread_cond_signal(&server->drained);
    pthread_mutex_unlock(&server->lock);
    return NULL;
}

static void admit_client(struct server *server, const pthread_attr_t *attr,
                         int fd, const struct sockaddr_in *address)
{
    char ip[INET_ADDRSTRLEN] = "unknown";
    pthread_t thread;

    if (inet_ntop(AF_INET, &address->sin_addr, ip, sizeof(ip)) == NULL)
        strcpy(ip, "unknown");

    pthread_mutex_lock(&server->lock);
    struct client *client = NULL;
    if (server->active < MAX_CLIENTS)
        client = malloc(sizeof(*client));

    if (client != NULL) {
        client->server = server;
        client->fd = fd;
        strcpy(client->ip, ip);
        server->active++;
        int error = pthread_create(&thread, attr, serve_client, client);
        if (error == 0) {
            log_client(ip, "connected", server->active, NULL);
            pthread_mutex_unlock(&server->lock);
            return;
        }
        fprintf(stderr, "pthread_create: %s\n", strerror(error));
        server->active--;
        free(client);
    }
    pthread_mutex_unlock(&server->lock);

    struct http_result result = { .status = 503, .method = "-", .target = "-" };
    result.sent = http_send_overloaded(fd);
    close(fd);
    pthread_mutex_lock(&server->lock);
    log_client(ip, "rejected", server->active, &result);
    pthread_mutex_unlock(&server->lock);
}

static int open_listener(uint16_t port)
{
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    const char *operation = "setsockopt";
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) == 0) {
        operation = "bind";
        if (bind(fd, (const struct sockaddr *)&address, sizeof(address)) == 0) {
            operation = "listen";
            if (listen(fd, MAX_CLIENTS) == 0)
                return fd;
        }
    }
    perror(operation);
    close(fd);
    return -1;
}

static int prepare_signals(sigset_t *wait_mask)
{
    sigset_t blocked;
    struct sigaction action = { .sa_handler = stop_server };

    if (sigemptyset(&blocked) < 0 || sigaddset(&blocked, SIGINT) < 0 ||
        sigaddset(&blocked, SIGTERM) < 0 || sigemptyset(&action.sa_mask) < 0 ||
        sigprocmask(SIG_BLOCK, &blocked, wait_mask) < 0 ||
        sigdelset(wait_mask, SIGINT) < 0 || sigdelset(wait_mask, SIGTERM) < 0 ||
        sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0) {
        perror("set up shutdown signals");
        return -1;
    }
    return 0;
}

static int accept_clients(int listener, struct server *server,
                          const pthread_attr_t *attr, const sigset_t *wait_mask)
{
    struct pollfd pending = { .fd = listener, .events = POLLIN };

    /* Workers inherit blocked signals. ppoll unblocks them only in main. */
    while (!stopping) {
        int ready = ppoll(&pending, 1, NULL, wait_mask);
        if (stopping)
            break;
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("ppoll");
            return -1;
        }
        if ((pending.revents & POLLIN) == 0) {
            fprintf(stderr, "Listener became unavailable\n");
            return -1;
        }

        struct sockaddr_in address;
        socklen_t length = sizeof(address);
        int client = accept(listener, (struct sockaddr *)&address, &length);
        if (client >= 0) {
            admit_client(server, attr, client, &address);
            continue;
        }
        if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED ||
            errno == EPROTO || errno == ENETDOWN || errno == ENONET ||
            errno == EHOSTDOWN || errno == EHOSTUNREACH ||
            errno == ENOPROTOOPT || errno == EOPNOTSUPP || errno == ENETUNREACH)
            continue;
        if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
            const struct timespec pause = { .tv_nsec = 100000000L };
            perror("accept");
            if (ppoll(NULL, 0, &pause, wait_mask) < 0 && errno != EINTR) {
                perror("ppoll");
                return -1;
            }
            continue;
        }
        perror("accept");
        return -1;
    }
    return 0;
}

int run_server(uint16_t port)
{
    struct server server = {
        .lock = PTHREAD_MUTEX_INITIALIZER,
        .drained = PTHREAD_COND_INITIALIZER
    };
    sigset_t wait_mask;
    pthread_attr_t attr;
    int status = -1;

    if (prepare_signals(&wait_mask) < 0)
        return -1;
    server.public_dir = open("public", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (server.public_dir < 0) {
        perror("open public");
        return -1;
    }

    int listener = open_listener(port);
    if (listener >= 0) {
        int error = pthread_attr_init(&attr);
        if (error == 0) {
            error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (error == 0) {
                printf("Listening on http://127.0.0.1:%u (limit %d clients)\n",
                       (unsigned)port, MAX_CLIENTS);
                fflush(stdout);
                status = accept_clients(listener, &server, &attr, &wait_mask);
            }
            pthread_attr_destroy(&attr);
        }
        if (error != 0)
            fprintf(stderr, "pthread attributes: %s\n", strerror(error));
        close(listener);
    }

    pthread_mutex_lock(&server.lock);
    while (server.active != 0)
        pthread_cond_wait(&server.drained, &server.lock);
    pthread_mutex_unlock(&server.lock);
    pthread_cond_destroy(&server.drained);
    pthread_mutex_destroy(&server.lock);
    close(server.public_dir);
    if (status == 0)
        puts("Server stopped");
    return status;
}
