/* 多个告警可同时出现，逐项按位 OR，不能用互斥的 else-if。 */
#include "services/vehicle_warnings.h"

unsigned int vehicle_warnings(const VehicleData *data)
{
    WarningFlag flags = WARNING_NONE;
    /* 无有效数据时不推算具体告警；调用者须另行显示数据故障，不能据 NONE 判断车辆正常。 */
    if(data == NULL || data->valid == 0) return flags;
    if(data->speed_kmh >= SPEED_LIMIT_KMH) flags |= WARNING_OVERSPEED;
    if(data->coolant_c >= COOLANT_LIMIT_C) flags |= WARNING_COOLANT_HIGH;
    if(data->fuel_percent <= LOW_FUEL_PERCENT) flags |= WARNING_LOW_FUEL;
    if(data->rpm >= RPM_LIMIT) flags |= WARNING_RPM_HIGH;

    return flags;
}
