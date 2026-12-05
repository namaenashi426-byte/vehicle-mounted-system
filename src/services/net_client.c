#define _POSIX_C_SOURCE 200809L

#include "services/net_client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NET_CLIENT_MAX_PAYLOAD 65535u
#define NET_CLIENT_HEADER 4u

struct NetClient {
    char* host;
    uint16_t port;

    pthread_t thread;
    pthread_mutex_t io_lock;
    pthread_mutex_t state_lock;
    int fd;
    int running;
    int started;

    NetClientMessageFn message_handler;
    void* message_user;
    NetClientStateFn state_handler;
    void* state_user;
};

static void notify_state(NetClient* client, int connected)
{
    NetClientStateFn handler;
    void* user;
    pthread_mutex_lock(&client->state_lock);
    handler = client->state_handler;
    user = client->state_user;
    pthread_mutex_unlock(&client->state_lock);
    if (handler)
        handler(connected, user);
}

static int wait_readable(int fd, int timeout_ms)
{
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int rc;
    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    if (rc <= 0)
        return rc;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
        return -1;
    return 1;
}

static int recv_all(int fd, uint8_t* buffer, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t n = recv(fd, buffer + done, length - done, 0);
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (n == 0)
            return 0;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (wait_readable(fd, 500) < 1)
                return -1;
            continue;
        }
        return -1;
    }
    return 1;
}

static int send_all(int fd, const uint8_t* buffer, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t n = send(fd, buffer + done, length - done, MSG_NOSIGNAL);
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 2000) < 0)
                return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int connect_to(const char* host, uint16_t port)
{
    struct addrinfo hints;
    struct addrinfo* result = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_text[8];
    snprintf(port_text, sizeof(port_text), "%u", (unsigned)port);

    if (getaddrinfo(host, port_text, &hints, &result) != 0)
        return -1;

    int fd = -1;
    for (struct addrinfo* ai = result; ai; ai = ai->ai_next) {
        int candidate = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (candidate < 0)
            continue;

        int flags = fcntl(candidate, F_GETFL, 0);
        const int original_flags = flags >= 0 ? flags : 0;
        if (flags >= 0)
            fcntl(candidate, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(candidate, ai->ai_addr, ai->ai_addrlen);
        if (rc < 0 && errno != EINPROGRESS) {
            close(candidate);
            continue;
        }
        if (rc < 0) {
            struct pollfd pfd;
            pfd.fd = candidate;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1, 3000);
            int err = 0;
            socklen_t err_len = sizeof(err);
            if (rc <= 0 ||
                getsockopt(candidate, SOL_SOCKET, SO_ERROR, &err, &err_len) < 0 ||
                err != 0) {
                close(candidate);
                continue;
            }
        }

        /* 连接建立后恢复阻塞模式，读线程阻塞在 recv，stop 用 shutdown 唤醒。 */
        if (flags >= 0)
            fcntl(candidate, F_SETFL, original_flags);

        int one = 1;
        setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        fd = candidate;
        break;
    }
    freeaddrinfo(result);
    return fd;
}

static int read_frame(NetClient* client, int fd)
{
    uint8_t header[NET_CLIENT_HEADER];
    int rc = recv_all(fd, header, sizeof(header));
    if (rc <= 0)
        return rc;

    uint32_t wire_length = 0;
    memcpy(&wire_length, header, sizeof(wire_length));
    const uint32_t length = ntohl(wire_length);
    if (length == 0 || length > NET_CLIENT_MAX_PAYLOAD)
        return -1;

    uint8_t* payload = malloc(length);
    if (!payload)
        return -1;
    rc = recv_all(fd, payload, length);
    if (rc > 0) {
        NetClientMessageFn handler;
        void* user;
        pthread_mutex_lock(&client->state_lock);
        handler = client->message_handler;
        user = client->message_user;
        pthread_mutex_unlock(&client->state_lock);
        if (handler)
            handler(payload, length, user);
    }
    free(payload);
    return rc;
}

static void sleep_while_running(NetClient* client, int milliseconds)
{
    while (milliseconds > 0) {
        pthread_mutex_lock(&client->state_lock);
        const int running = client->running;
        pthread_mutex_unlock(&client->state_lock);
        if (!running)
            return;
        struct timespec delay;
        delay.tv_sec = 0;
        delay.tv_nsec = (long)(milliseconds > 100 ? 100 : milliseconds) * 1000000L;
        nanosleep(&delay, NULL);
        milliseconds -= milliseconds > 100 ? 100 : milliseconds;
    }
}

static void* client_thread(void* argument)
{
    NetClient* client = argument;
    for (;;) {
        pthread_mutex_lock(&client->state_lock);
        const int running = client->running;
        pthread_mutex_unlock(&client->state_lock);
        if (!running)
            break;

        int fd = connect_to(client->host, client->port);
        if (fd < 0) {
            sleep_while_running(client, 500);
            continue;
        }

        pthread_mutex_lock(&client->io_lock);
        client->fd = fd;
        pthread_mutex_unlock(&client->io_lock);
        notify_state(client, 1);

        while (read_frame(client, fd) > 0) {
        }

        pthread_mutex_lock(&client->io_lock);
        int close_fd = 0;
        if (client->fd == fd) {
            client->fd = -1;
            close_fd = 1;
        }
        pthread_mutex_unlock(&client->io_lock);
        if (close_fd)
            close(fd);
        notify_state(client, 0);
        sleep_while_running(client, 500);
    }
    return NULL;
}

NetClient* net_client_create(const char* host, uint16_t port)
{
    if (!host || !host[0])
        return NULL;
    NetClient* client = calloc(1, sizeof(*client));
    if (!client)
        return NULL;
    client->host = strdup(host);
    if (!client->host) {
        free(client);
        return NULL;
    }
    client->port = port;
    client->fd = -1;
    pthread_mutex_init(&client->io_lock, NULL);
    pthread_mutex_init(&client->state_lock, NULL);
    return client;
}

void net_client_destroy(NetClient* client)
{
    if (!client)
        return;
    net_client_stop(client);
    pthread_mutex_destroy(&client->io_lock);
    pthread_mutex_destroy(&client->state_lock);
    free(client->host);
    free(client);
}

int net_client_start(NetClient* client)
{
    if (!client)
        return -1;
    pthread_mutex_lock(&client->state_lock);
    if (client->started) {
        pthread_mutex_unlock(&client->state_lock);
        return 0;
    }
    client->running = 1;
    client->started = 1;
    pthread_mutex_unlock(&client->state_lock);

    if (pthread_create(&client->thread, NULL, client_thread, client) != 0) {
        pthread_mutex_lock(&client->state_lock);
        client->running = 0;
        client->started = 0;
        pthread_mutex_unlock(&client->state_lock);
        return -1;
    }
    return 0;
}

int net_client_reconnect(NetClient* client)
{
    if (!client)
        return -1;
    net_client_stop(client);
    return net_client_start(client);
}

void net_client_stop(NetClient* client)
{
    if (!client)
        return;
    pthread_mutex_lock(&client->state_lock);
    const int was_started = client->started;
    client->running = 0;
    pthread_mutex_unlock(&client->state_lock);

    pthread_mutex_lock(&client->io_lock);
    if (client->fd >= 0) {
        shutdown(client->fd, SHUT_RDWR);
        close(client->fd);
        client->fd = -1;
    }
    pthread_mutex_unlock(&client->io_lock);

    if (was_started) {
        pthread_join(client->thread, NULL);
        pthread_mutex_lock(&client->state_lock);
        client->started = 0;
        pthread_mutex_unlock(&client->state_lock);
    }
}

int net_client_send(NetClient* client, const void* data, size_t length)
{
    if (!client || !data || length == 0 || length > NET_CLIENT_MAX_PAYLOAD)
        return -1;

    uint8_t header[NET_CLIENT_HEADER];
    const uint32_t wire_length = htonl((uint32_t)length);
    memcpy(header, &wire_length, sizeof(wire_length));

    int rc = -1;
    pthread_mutex_lock(&client->io_lock);
    if (client->fd >= 0) {
        rc = send_all(client->fd, header, sizeof(header));
        if (rc == 0)
            rc = send_all(client->fd, data, length);
    }
    pthread_mutex_unlock(&client->io_lock);
    return rc;
}

void net_client_set_message_handler(NetClient* client,
                                    NetClientMessageFn handler,
                                    void* user)
{
    if (!client)
        return;
    pthread_mutex_lock(&client->state_lock);
    client->message_handler = handler;
    client->message_user = user;
    pthread_mutex_unlock(&client->state_lock);
}

void net_client_set_state_handler(NetClient* client,
                                  NetClientStateFn handler,
                                  void* user)
{
    if (!client)
        return;
    pthread_mutex_lock(&client->state_lock);
    client->state_handler = handler;
    client->state_user = user;
    pthread_mutex_unlock(&client->state_lock);
}
