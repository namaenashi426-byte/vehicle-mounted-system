#ifndef VEHICLE_WARNINGS_H
#define VEHICLE_WARNINGS_H

#include "hal/vehicle_data.h"

/* 告警位掩码：用 | 组合，用 & 判断。 */
typedef enum {
    WARNING_NONE          = 0,          // 0000 正常
    WARNING_OVERSPEED     = 1u << 0,    // 0001 超速
    WARNING_COOLANT_HIGH  = 1u << 1,    // 0010 水温过高
    WARNING_LOW_FUEL      = 1u << 2,    // 0100 油量过低
    WARNING_RPM_HIGH      = 1u << 3     // 1000 转速过高
} WarningFlag;

/* 演示用告警阈值。 */
#define SPEED_LIMIT_KMH      120.0
#define COOLANT_LIMIT_C      100.0
#define LOW_FUEL_PERCENT     10
#define RPM_LIMIT            6000

/* 返回组合告警；NULL/无效数据返回 NONE，数据故障由上层处理。 */
unsigned int vehicle_warnings(const VehicleData *data);

#endif
