#ifndef NMEA_H
#define NMEA_H

#include <stddef.h>

typedef struct {
    int valid;           // 定位是否有效，不是解析成功标志
    long long utc_time;  // UTC hhmmss，无日期，不是时间戳
    int utc_millisecond; // 毫秒部分，如 .5 对应 500
    double lat;          // 十进制纬度，北正南负，范围 -90..90
    double lon;          // 十进制经度，东正西负，范围 -180..180
    int fix_quality;     // 定位质量：0 无效，1 GPS，2 DGPS...
    int satellites;      // 卫星数
    double hdop;         // 水平精度因子；空字段按 0 处理
    int has_date;        // 是否从 RMC 合并到日期
    int year;            // 2000+yy
    int month;           // 1..12
    int day;             // 1..31
    double speed_kmh;    // RMC 对地速度，km/h
    double course_deg;   // RMC 航向，度
} GpsFix;

typedef struct {
    int valid;           // RMC 状态 A=有效，V=无效
    long long utc_time;
    int utc_millisecond;
    int year;
    int month;
    int day;
    double lat;
    double lon;
    double speed_knots;
    double course_deg;
} GpsRmc;

/* 解析 GGA；0 成功，-1 失败且清零非空 out。
 * 解析成功也可能无定位，须另看 out->valid。 */
int nmea_parse_gga(const char *sentence, GpsFix *out);

/* 解析 RMC；0 成功，-1 失败且清零非空 out。
 * valid 仍由状态字段 A/V 决定。 */
int nmea_parse_rmc(const char *sentence, GpsRmc *out);

#endif
