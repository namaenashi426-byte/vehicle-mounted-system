/* 命令行演示：更新并打印 10 次后退出；图形入口见 src/ui/main.cpp。 */
#include "app/app.h"

#define COUNT    10
#define DEBUG    LOG_LEVEL_DEBUG
#define TICK_MS  100 * 1000000L  // timespec.tv_nsec 使用纳秒，这里表示 100ms

int main(void)
{
    AppConfig app;


    /* 调试时可调用 log_set_level(DEBUG)，默认 INFO。 */

    /*启动 app*/
    if (app_init(&app)) {
        log_err("app init failed !", NULL);
        return 1;
    }

    /* nanosleep 的参数由秒和纳秒组成，传 NULL 表示不接收被信号打断后的剩余时间。 */
    struct timespec tick = {
        .tv_sec = 0,
        .tv_nsec = TICK_MS
    };

    int count = COUNT;
    while(count) {
        if (app_step(&app) != 0) {
            log_err("app_step failed", NULL);
            app_shutdown(&app);
            return 1;
        }

        printf("state = %s ", app_state_name(app_get_state()));
        printf("speed=%.1f km/h, rpm=%d, coolant=%.1f C, fuel=%d%%\n",
               app.vehicle_data.speed_kmh,
               app.vehicle_data.rpm,
               app.vehicle_data.coolant_c,
               app.vehicle_data.fuel_percent);
        
        /* parse 会在告警变化时自行记日志，因此这里不再重复 printf。 */
        app_warnings_parse(app_get_warnings());
        
        if (app.gps_updated) {
            printf("valid=%d fix=%d sats=%d lat=%.6f lon=%.6f\n\n",
               app.fix.valid, app.fix.fix_quality,
               app.fix.satellites, app.fix.lat, app.fix.lon);
        }

        count--;

        nanosleep(&tick, NULL);
    }
    
    /*关闭 app*/
    app_shutdown(&app);
    return 0;
}
