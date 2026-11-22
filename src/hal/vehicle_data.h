#ifndef VEHICLE_DATA_H
#define VEHICLE_DATA_H

#include <stddef.h>

typedef struct{
    int valid;            // 数据有效性
    double speed_kmh;     // 车速，km/h
    int rpm;              // 发动机转速，转/分钟
    double coolant_c;     // 冷却液温度，摄氏度
    int fuel_percent;     // 剩余燃油百分比，0..100
}VehicleData;

/* 数据写入 out：0 读取完成，-1 失败；仍须检查 out->valid，当前为 mock 实现。 */
int vehicle_data_read(VehicleData* out);

#endif
