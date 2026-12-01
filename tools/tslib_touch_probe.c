/*
 * tslib 触控原始采样探针
 *
 * 用途：不启动 Qt，只通过 tslib 读取触摸样本，观察：
 *   - 两指落下时 tslib 产生多少个样本、间隔多久；
 *   - 按下到释放的总时长；
 *   - 位移超过 40px 的样本数（对应 UI 里的 m_moveSamples）。
 *
 * 编译（WSL，ARM sysroot）：
 *   SYSROOT=/home/namaenashi/100ask_imx6ull-sdk/ToolChain/arm-buildroot-linux-gnueabihf_sdk-buildroot/arm-buildroot-linux-gnueabihf/sysroot
 *   CC=/home/namaenashi/100ask_imx6ull-sdk/ToolChain/arm-buildroot-linux-gnueabihf_sdk-buildroot/bin/arm-buildroot-linux-gnueabihf-gcc
 *   $CC --sysroot=$SYSROOT -O2 -Wall -Wextra -o tslib_touch_probe tools/tslib_touch_probe.c -L$SYSROOT/usr/lib -lts
 *
 * 板端：
 *   ./tslib_touch_probe -d /dev/input/event1
 *   ./tslib_touch_probe -r -d /dev/input/event1   # 读 raw 样本，绕过校准
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <tslib.h>

static volatile sig_atomic_t stop_requested = 0;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int abs_int(int v)
{
    return v < 0 ? -v : v;
}

static void usage(const char* argv0)
{
    printf("usage: %s [-r] [-d device]\n", argv0);
    printf("  -r          use ts_read_raw (no calibration)\n");
    printf("  -d device   default /dev/input/event1\n");
}

int main(int argc, char** argv)
{
    const char* device = "/dev/input/event1";
    int raw = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-r") == 0) {
            raw = 1;
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            device = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);

    struct tsdev* ts = ts_open(device, 0);
    if (!ts) {
        fprintf(stderr, "ts_open(%s) failed: %s\n", device, strerror(errno));
        return 1;
    }
    if (!raw && ts_config(ts) != 0) {
        fprintf(stderr, "ts_config failed; continuing with current calibration\n");
    }

    printf("tslib probe: device=%s mode=%s\n", device, raw ? "raw" : "calibrated");
    printf("Press touch / slide / two fingers. Ctrl+C to stop.\n");
    printf("seq  time_ms  dt   x     y    pressure  dx   dy   dist  qualified\n");

    int seq = 0;
    int touching = 0;
    int start_x = 0;
    int start_y = 0;
    int last_x = 0;
    int last_y = 0;
    int qualified = 0;
    long long touch_start_ms = 0;
    long long last_ms = 0;

    while (!stop_requested) {
        struct ts_sample sample;
        const int rc = raw ? ts_read_raw(ts, &sample, 1) : ts_read(ts, &sample, 1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "ts_read failed: %s\n", strerror(errno));
            break;
        }
        if (rc == 0)
            continue;

        const long long ms = now_ms();
        const int dt = last_ms == 0 ? 0 : (int)(ms - last_ms);
        last_ms = ms;

        if (sample.pressure > 0) {
            if (!touching) {
                touching = 1;
                start_x = sample.x;
                start_y = sample.y;
                last_x = sample.x;
                last_y = sample.y;
                qualified = 0;
                touch_start_ms = ms;
            }
            const int total_dx = sample.x - start_x;
            const int total_dy = sample.y - start_y;
            if (abs_int(total_dx) >= 40 || abs_int(total_dy) >= 40)
                ++qualified;
            const int dx = sample.x - last_x;
            const int dy = sample.y - last_y;
            const int dist = abs_int(dx) > abs_int(dy) ? abs_int(dx) : abs_int(dy);
            printf("%3d  %7lld  %4d  %4d  %4d  %3d      %4d %4d  %4d  %2d\n",
                   ++seq, ms, dt, sample.x, sample.y, sample.pressure,
                   dx, dy, dist, qualified);
        } else if (touching) {
            const long long duration = ms - touch_start_ms;
            printf("END  duration=%lldms samples=%d qualified=%d start=(%d,%d) end=(%d,%d) total=(%d,%d)\n",
                   duration, seq, qualified, start_x, start_y,
                   sample.x, sample.y,
                   sample.x - start_x, sample.y - start_y);
            touching = 0;
            seq = 0;
            qualified = 0;
        }
        last_x = sample.x;
        last_y = sample.y;
    }

    if (touching) {
        printf("STOP duration=%lldms samples=%d qualified=%d\n",
               now_ms() - touch_start_ms, seq, qualified);
    }
    ts_close(ts);
    return 0;
}
