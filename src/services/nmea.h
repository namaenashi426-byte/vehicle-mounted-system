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
} GpsFix;

/* 解析 GGA 文本（输入只读）：0 成功，-1 失败且清零非空 out。
 * 解析成功也可能无定位，须另看 out->valid。 */
int nmea_parse_gga(const char *sentence, GpsFix *out);

#endif
