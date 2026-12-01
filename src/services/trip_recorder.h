#ifndef TRIP_RECORDER_H
#define TRIP_RECORDER_H

#include <stddef.h>
#include <stdio.h>

#include "services/nmea.h"

#define TRIP_RECORDER_PATH_LEN 256

/*
 * 行程记录器：只负责有效定位点、距离累计和 CSV 追加。
 * 不把 GGA 的 hhmmss 当成完整日期时间；wall_time 由本机时钟单独记录。
 */
typedef struct {
    FILE *file;
    char path[TRIP_RECORDER_PATH_LEN];
    double distance_km;
    int points;
    int recording;
    int has_last;
    int segment;
    int segment_started;
    long long last_add_ms;
    double last_lat;
    double last_lon;
} TripRecorder;

#define TRIP_TIME_LEN 32

typedef struct {
    int points;
    double distance_km;
    char first_wall[TRIP_TIME_LEN];
    char last_wall[TRIP_TIME_LEN];
    char first_gps[TRIP_TIME_LEN];
    char last_gps[TRIP_TIME_LEN];
    int segments;
} TripSummary;

typedef struct {
    double lat;
    double lon;
} TripPoint;

/* 创建 dir（必要时递归创建）；若已有 trip_*.csv，续写最新文件并恢复距离/点数，
 * 否则新建 trip_YYYYmmdd_HHMMSS.csv。0 成功，-1 失败。 */
int trip_recorder_open(TripRecorder *recorder, const char *dir);

/* 结束当前行程并立即开始一个新的 CSV（同一目录、文件名冲突加后缀）。
 * 调用前须先 trip_recorder_close；0 成功，-1 失败。 */
int trip_recorder_start_new(TripRecorder *recorder, const char *dir);

/* 追加一个有效定位；无效/重复点忽略。
 * 1 已写入，0 忽略，-1 写失败（recording 会被置 0）。 */
int trip_recorder_add(TripRecorder *recorder, const GpsFix *fix);

/* 关闭文件；可重复调用。 */
void trip_recorder_close(TripRecorder *recorder);

/* 读取 CSV 摘要；0 成功，-1 失败。 */
int trip_recorder_read_summary(const char *path, TripSummary *summary);

/* 读取轨迹点到 points[0..capacity-1]；返回点数，-1 失败。 */
int trip_recorder_load_points(const char *path, TripPoint *points, int capacity);

/* 导出无时间字段的 GPX（避免把无日期的 GGA/本地时钟伪造成 UTC）；
 * 返回写入点数，-1 失败。 */
int trip_recorder_export_gpx(const char *csv_path, const char *gpx_path);

double trip_recorder_distance_km(const TripRecorder *recorder);
int trip_recorder_points(const TripRecorder *recorder);
int trip_recorder_is_recording(const TripRecorder *recorder);
const char *trip_recorder_path(const TripRecorder *recorder);

/* 测试/复用用的大圆距离，单位 km。 */
double trip_recorder_haversine_km(double lat1, double lon1,
                                  double lat2, double lon2);

#endif
