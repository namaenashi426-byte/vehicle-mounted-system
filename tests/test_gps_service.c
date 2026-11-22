#define _GNU_SOURCE
#include "test_common.h"
#include "services/gps_service.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static int destroy_failures = 0;
int __real_pthread_mutex_destroy(pthread_mutex_t *mutex);
int __wrap_pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    const int result = __real_pthread_mutex_destroy(mutex);
    if (result != 0) ++destroy_failures;
    return result;
}

static long long monotonic_ms(void)
{
    struct timespec now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int main(void)
{
    /* 伪终端替代 UART，验证实际 read/termios/线程/队列，不访问 /dev/ttymxc5。 */
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(master >= 0);
    CHECK(grantpt(master) == 0 && unlockpt(master) == 0);
    char device[128];
    snprintf(device, sizeof(device), "%s", ptsname(master));
    GpsService gps;
    memset(&gps, 0, sizeof(gps));
    CHECK(gps_service_start(&gps, device) == GPS_NORMAL);
    GpsFix fix;
    const long long empty_start = monotonic_ms();
    CHECK(gps_service_get(&gps, &fix) == DATA_NOT_GET);
    CHECK(monotonic_ms() - empty_start < 100);

    const char *body = "GPGGA,123519.250,4807.038,N,01131.000,E,1,08,0.9,0,M,0,M,,";
    unsigned int sum = 0;
    for (const char *p = body; *p; ++p) sum ^= (unsigned char)*p;
    char line[256];
    const int length = snprintf(line, sizeof(line), "$%s*%02X\r\n", body, sum);
    CHECK(write(master, line, 12) == 12);
    usleep(20000);                     // 把一句拆成两次写入，覆盖跨 read 的行缓冲
    CHECK(write(master, line + 12, (size_t)length - 12) == length - 12);
    const long long deadline = monotonic_ms() + 2000;
    int received = 0;
    while (monotonic_ms() < deadline) {
        if (gps_service_get(&gps, &fix) == DATA_GET) { received = 1; break; }
        usleep(10000);
    }
    CHECK(received && fix.valid && fix.utc_millisecond == 250);
    long long stop_start = monotonic_ms();
    gps_service_stop(&gps);
    CHECK(monotonic_ms() - stop_start < 1800);
    CHECK(gps.gps_started == 0 && gps.fd == -1 && destroy_failures == 0);
    gps_service_stop(&gps);           // 重复 stop 不访问已销毁的 mutex

    for (int cycle = 0; cycle < 2; ++cycle) {
        CHECK(gps_service_start(&gps, device) == GPS_NORMAL);
        usleep(20000);
        stop_start = monotonic_ms();
        gps_service_stop(&gps);
        CHECK(monotonic_ms() - stop_start < 1800);
        CHECK(destroy_failures == 0 && gps.fd == -1);
    }
    close(master);
    CHECK(gps_service_start(&gps, "/nonexistent/vehicle-review-uart") == GPS_EXIT);
    CHECK(gps.gps_started == 0 && gps.fd == -1);
    printf("PASS gps_service: %d checks; mutex destroy failures=%d\n", checks, destroy_failures);
    return 0;
}
