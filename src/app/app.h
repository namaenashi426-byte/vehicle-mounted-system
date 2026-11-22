#ifndef APP_H
#define APP_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include "hal/vehicle_data.h"
#include "services/log.h"
#include "services/settings.h"
#include "services/vehicle_warnings.h"
#include "services/gps_service.h"

#define GPS_SERIAL    "/dev/ttymxc5"

typedef enum {
    APP_STATE_INIT,         // 等待首次更新
    APP_STATE_RUNNING,
    APP_STATE_FAULT,        // 故障后拒绝继续更新
    APP_STATE_SHUTDOWN
}AppState;

typedef struct {
    Settings settings;
    VehicleData vehicle_data;
    GpsFix fix;
    GpsService gps;

    struct timespec last_gps_time;     // 最后收数的单调时钟时间
    int gps_updated;                   // 本次 app_step 是否取到新 GPS
}AppConfig;

/* 初始化：0 成功，-1 失败；GPS 可选，活动实例不可重复初始化。 */
int app_init(AppConfig* app);

/* 周期更新：0 成功，-1 表示参数、状态或车辆数据无效。 */
int app_step(AppConfig* app);

/* 保存配置并停止 GPS，在 init 成功后调用。 */
void app_shutdown(AppConfig* app);
AppState app_get_state(void);
const char* app_state_name(AppState state);

unsigned int app_get_warnings(void);

/* 返回告警字符串，下次调用会覆盖；使用内部静态内存，不要 free。 */
const char* app_warnings_parse(WarningFlag flag);

#endif
