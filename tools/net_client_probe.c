#define _POSIX_C_SOURCE 200809L

#include "services/net_client.h"

#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested = 0;
static _Atomic int g_connected = 0;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void on_message(const uint8_t* data, size_t len, void* user)
{
    (void)user;
    printf("[recv %zu] ", len);
    fwrite(data, 1, len, stdout);
    printf("\n");
}

static void on_state(int connected, void* user)
{
    (void)user;
    atomic_store(&g_connected, connected ? 1 : 0);
    printf("[state] %s\n", connected ? "connected" : "disconnected");
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void usage(const char* argv0)
{
    printf("usage: %s [-h host] [-p port] [-t seconds]\n", argv0);
    printf("  -h host      default 127.0.0.1 (reverse SSH tunnel)\n");
    printf("  -p port      default 19000\n");
    printf("  -t seconds   run duration, default 0 = until Ctrl+C\n");
}

int main(int argc, char** argv)
{
    const char* host = "127.0.0.1";
    uint16_t port = 19000;
    int duration = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = (uint16_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            duration = atoi(argv[++i]);
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);

    NetClient* client = net_client_create(host, port);
    if (!client) {
        fprintf(stderr, "net_client_create failed\n");
        return 1;
    }
    net_client_set_message_handler(client, on_message, NULL);
    net_client_set_state_handler(client, on_state, NULL);
    if (net_client_start(client) != 0) {
        fprintf(stderr, "net_client_start failed\n");
        net_client_destroy(client);
        return 1;
    }

    printf("net_client_probe: target=%s:%u\n", host, (unsigned)port);
    const long long start_ms = now_ms();
    long long last_ping_ms = 0;
    unsigned sequence = 0;

    while (!stop_requested) {
        const long long ms = now_ms();
        if (duration > 0 && ms - start_ms >= (long long)duration * 1000)
            break;
        if (ms - last_ping_ms >= 3000) {
            char payload[64];
            const int length = snprintf(payload, sizeof(payload),
                                        "PING %u", ++sequence);
            if (atomic_load(&g_connected) &&
                length > 0 &&
                net_client_send(client, payload, (size_t)length) == 0) {
                printf("[send] %s\n", payload);
            } else if (atomic_load(&g_connected)) {
                printf("[send failed] %s\n", payload);
            }
            last_ping_ms = ms;
        }
        struct timespec delay;
        delay.tv_sec = 0;
        delay.tv_nsec = 100000000L;
        nanosleep(&delay, NULL);
    }

    printf("stopping\n");
    net_client_destroy(client);
    return 0;
}
