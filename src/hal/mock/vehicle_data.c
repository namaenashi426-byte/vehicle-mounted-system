/* 按调用次数生成演示数据，变化速度取决于调用频率，不读取真实传感器。 */
#include <stdio.h>
#include "hal/vehicle_data.h"

static unsigned int tick = 0;

int vehicle_data_read(VehicleData* out)
{
    if (out == NULL) return -1;

    unsigned int t = tick % 60;  // 循环相位 0..59，与现实时间无关

    

    out->speed_kmh = 40.0 + t;              // 40..99 km/h
    out->rpm = 1500 + t * 60;               // 1500..5040
    out->coolant_c = 85.0 + (t % 20) * 0.5; // 85..94.5 C
    out->fuel_percent = 80 - (t % 50);      // 31..80 %
    out->valid = 1;

    /* 在相位 30/40 注入四种告警，方便观察界面。
     * t==60 是冗余条件：上面已取模，相位只能为 0..59，不会命中这一项。 */
    if (t == 30 || t == 40 || t == 60) {
        out->speed_kmh = 130.0;
        out->rpm = 6500;
        out->coolant_c = 105.0;
        out->fuel_percent = 8;
    }

    tick++;
    return 0;
}
