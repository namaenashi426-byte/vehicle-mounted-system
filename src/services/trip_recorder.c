#define _POSIX_C_SOURCE 200809L

#include "services/trip_recorder.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define TRIP_EARTH_RADIUS_KM 6371.0088
#define TRIP_MIN_MOVE_KM 0.001   /* 1 米：过滤静止漂移，避免距离虚增 */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static long long trip_monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* gps_date 是 YYYY-MM-DD；utc_time 是 hhmmss。返回空串表示无可信 GPS 时间。 */
static void format_gps_time(const char *gps_date, long long utc_time,
                            int utc_ms, char *out, size_t out_size)
{
    out[0] = '\0';
    if (!gps_date || strlen(gps_date) != 10 || strcmp(gps_date, "-") == 0)
        return;
    if (utc_time < 0 || utc_time > 235959)
        return;
    const int hour = (int)(utc_time / 10000);
    const int minute = (int)(utc_time / 100 % 100);
    const int second = (int)(utc_time % 100);
    if (utc_ms < 0 || utc_ms > 999)
        return;
    snprintf(out, out_size, "%s %02d:%02d:%02d UTC",
             gps_date, hour, minute, second);
}

static void format_gps_iso(const char *gps_date, long long utc_time,
                           char *out, size_t out_size)
{
    out[0] = '\0';
    if (!gps_date || strlen(gps_date) != 10 || strcmp(gps_date, "-") == 0)
        return;
    if (utc_time < 0 || utc_time > 235959)
        return;
    const int hour = (int)(utc_time / 10000);
    const int minute = (int)(utc_time / 100 % 100);
    const int second = (int)(utc_time % 100);
    snprintf(out, out_size, "%sT%02d:%02d:%02dZ",
             gps_date, hour, minute, second);
}

double trip_recorder_haversine_km(double lat1, double lon1,
                                  double lat2, double lon2)
{
    const double rad = M_PI / 180.0;
    const double dlat = (lat2 - lat1) * rad;
    const double dlon = (lon2 - lon1) * rad;
    const double a = sin(dlat / 2.0) * sin(dlat / 2.0) +
        cos(lat1 * rad) * cos(lat2 * rad) *
        sin(dlon / 2.0) * sin(dlon / 2.0);
    return TRIP_EARTH_RADIUS_KM * 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
}

static int ensure_dir(const char *dir)
{
    char path[TRIP_RECORDER_PATH_LEN];
    const size_t len = strlen(dir);
    if (len == 0 || len >= sizeof(path))
        return -1;

    memcpy(path, dir, len + 1);
    for (char *p = path + 1; *p != '\0'; ++p) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(path, 0755) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(path, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int find_latest_trip(const char *dir, char *path, size_t path_size)
{
    DIR *dp = opendir(dir);
    if (!dp)
        return -1;

    char latest[TRIP_RECORDER_PATH_LEN] = {0};
    struct dirent *entry;
    while ((entry = readdir(dp)) != NULL) {
        if (strncmp(entry->d_name, "trip_", 5) != 0)
            continue;
        const size_t len = strlen(entry->d_name);
        if (len < 9 || strcmp(entry->d_name + len - 4, ".csv") != 0)
            continue;
        if (strcmp(entry->d_name, latest) > 0)
            snprintf(latest, sizeof(latest), "%s", entry->d_name);
    }
    closedir(dp);

    if (latest[0] == '\0')
        return -1;
    const int n = snprintf(path, path_size, "%s/%s", dir, latest);
    return (n < 0 || (size_t)n >= path_size) ? -1 : 0;
}

static void load_existing_summary(TripRecorder *recorder)
{
    FILE *file = fopen(recorder->path, "r");
    if (!file)
        return;

    char line[256];
    if (!fgets(line, sizeof(line), file)) {
        fclose(file);
        return;
    }

    while (fgets(line, sizeof(line), file) != NULL) {
        char wall[40];
        double lat = 0.0;
        double lon = 0.0;
        long long utc = 0;
        int ms = 0;
        int quality = 0;
        int satellites = 0;
        double distance = 0.0;
        if (sscanf(line, "%39[^,],%lf,%lf,%lld,%d,%d,%d,%lf",
                   wall, &lat, &lon, &utc, &ms, &quality,
                   &satellites, &distance) != 8)
            continue;
        recorder->last_lat = lat;
        recorder->last_lon = lon;
        recorder->has_last = 1;
        recorder->distance_km = distance;
        ++recorder->points;
    }
    fclose(file);
}

static int write_header(TripRecorder *recorder)
{
    if (fprintf(recorder->file,
                "wall_time,lat,lon,utc_time,utc_ms,fix_quality,satellites,distance_km,gps_date,speed_kmh,segment\n") < 0 ||
        fflush(recorder->file) != 0) {
        fclose(recorder->file);
        recorder->file = NULL;
        return -1;
    }
    return 0;
}

int trip_recorder_start_new(TripRecorder *recorder, const char *dir)
{
    if (!recorder || !dir)
        return -1;

    memset(recorder, 0, sizeof(*recorder));
    if (ensure_dir(dir) != 0)
        return -1;

    const time_t now = time(NULL);
    struct tm local;
    if (localtime_r(&now, &local) == NULL)
        return -1;

    char stamp[32];
    if (strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local) == 0)
        return -1;

    for (int suffix = 0; suffix < 100; ++suffix) {
        if (suffix == 0) {
            snprintf(recorder->path, sizeof(recorder->path),
                     "%s/trip_%s.csv", dir, stamp);
        } else {
            snprintf(recorder->path, sizeof(recorder->path),
                     "%s/trip_%s_%d.csv", dir, stamp, suffix);
        }
        if (access(recorder->path, F_OK) != 0)
            break;
    }

    recorder->file = fopen(recorder->path, "w");
    if (!recorder->file)
        return -1;
    if (write_header(recorder) != 0)
        return -1;

    recorder->recording = 1;
    return 0;
}

int trip_recorder_open(TripRecorder *recorder, const char *dir)
{
    if (!recorder || !dir)
        return -1;

    memset(recorder, 0, sizeof(*recorder));
    if (ensure_dir(dir) != 0)
        return -1;

    /*
     * 续写目录中字典序最新的 trip_*.csv。
     * 这样重启后距离/点数不会归零；要开始新行程调用 start_new。
     */
    if (find_latest_trip(dir, recorder->path, sizeof(recorder->path)) == 0) {
        load_existing_summary(recorder);
        recorder->file = fopen(recorder->path, "a");
        if (!recorder->file)
            return -1;
        recorder->recording = 1;
        recorder->segment = 1;
        recorder->segment_started = 1;
        recorder->last_add_ms = trip_monotonic_ms();
        return 0;
    }

    return trip_recorder_start_new(recorder, dir);
}

int trip_recorder_add(TripRecorder *recorder, const GpsFix *fix)
{
    if (!recorder || !fix || !recorder->recording || !recorder->file)
        return -1;
    if (!fix->valid || fix->fix_quality <= 0 ||
        fix->satellites < 4 ||
        (fix->hdop > 5.0 && fix->hdop > 0.0) ||
        fix->lat < -90.0 || fix->lat > 90.0 ||
        fix->lon < -180.0 || fix->lon > 180.0) {
        /* 定位失效/质量差：结束当前 segment，下一次有效点重新起段。 */
        recorder->segment_started = 0;
        recorder->has_last = 0;
        return 0;
    }

    const long long now_ms = trip_monotonic_ms();
    if (!recorder->segment_started) {
        ++recorder->segment;
        recorder->segment_started = 1;
        recorder->has_last = 0;
    } else if (recorder->last_add_ms > 0 &&
               now_ms - recorder->last_add_ms > 3000) {
        ++recorder->segment;
        recorder->has_last = 0;
    }

    double delta = 0.0;
    if (recorder->has_last) {
        delta = trip_recorder_haversine_km(
            recorder->last_lat, recorder->last_lon, fix->lat, fix->lon);
        if (delta > 2.0) {
            /* 1 秒级更新下 2km 跳跃不可信：断段，不把直线当轨迹。 */
            ++recorder->segment;
            recorder->has_last = 0;
            delta = 0.0;
        } else if (delta < TRIP_MIN_MOVE_KM) {
            recorder->last_add_ms = now_ms;
            return 0;
        }
    }

    const time_t now = time(NULL);
    struct tm local;
    char wall[32] = "--";
    if (localtime_r(&now, &local) != NULL)
        strftime(wall, sizeof(wall), "%Y-%m-%d %H:%M:%S", &local);

    char gps_date[16] = "-";
    if (fix->has_date)
        snprintf(gps_date, sizeof(gps_date), "%04d-%02d-%02d",
                 fix->year, fix->month, fix->day);

    if (fprintf(recorder->file, "%s,%.7f,%.7f,%lld,%d,%d,%d,%.6f,%s,%.3f,%d\n",
                wall, fix->lat, fix->lon, fix->utc_time,
                fix->utc_millisecond, fix->fix_quality, fix->satellites,
                recorder->distance_km + delta, gps_date, fix->speed_kmh,
                recorder->segment) < 0 ||
        fflush(recorder->file) != 0) {
        recorder->recording = 0;
        return -1;
    }

    recorder->distance_km += delta;
    recorder->last_lat = fix->lat;
    recorder->last_lon = fix->lon;
    recorder->has_last = 1;
    recorder->last_add_ms = now_ms;
    ++recorder->points;
    return 1;
}

void trip_recorder_close(TripRecorder *recorder)
{
    if (!recorder)
        return;
    if (recorder->file)
        fclose(recorder->file);
    recorder->file = NULL;
    recorder->recording = 0;
}

int trip_recorder_read_summary(const char *path, TripSummary *summary)
{
    if (!path || !summary)
        return -1;

    memset(summary, 0, sizeof(*summary));
    FILE *file = fopen(path, "r");
    if (!file)
        return -1;

    char line[256];
    if (!fgets(line, sizeof(line), file)) {
        fclose(file);
        return -1;
    }

    int last_segment = -1;
    while (fgets(line, sizeof(line), file) != NULL) {
        char wall[TRIP_TIME_LEN];
        double lat = 0.0;
        double lon = 0.0;
        long long utc = 0;
        int ms = 0;
        int quality = 0;
        int satellites = 0;
        double distance = 0.0;
        char gps_date[16] = "-";
        double speed = 0.0;
        int segment = 1;
        const int parsed = sscanf(
            line, "%31[^,],%lf,%lf,%lld,%d,%d,%d,%lf,%15[^,],%lf,%d",
            wall, &lat, &lon, &utc, &ms, &quality,
            &satellites, &distance, gps_date, &speed, &segment);
        if (parsed < 8)
            continue;

        char gps_time[TRIP_TIME_LEN];
        format_gps_time(gps_date, utc, ms, gps_time, sizeof(gps_time));
        if (summary->points == 0) {
            snprintf(summary->first_wall, sizeof(summary->first_wall), "%s", wall);
            snprintf(summary->first_gps, sizeof(summary->first_gps), "%s", gps_time);
        }
        snprintf(summary->last_wall, sizeof(summary->last_wall), "%s", wall);
        snprintf(summary->last_gps, sizeof(summary->last_gps), "%s", gps_time);
        summary->distance_km = distance;
        if (segment != last_segment) {
            ++summary->segments;
            last_segment = segment;
        }
        ++summary->points;
    }
    fclose(file);
    return 0;
}

int trip_recorder_load_points(const char *path, TripPoint *points, int capacity)
{
    if (!path || !points || capacity <= 0)
        return -1;

    FILE *file = fopen(path, "r");
    if (!file)
        return -1;

    char line[256];
    if (!fgets(line, sizeof(line), file)) {
        fclose(file);
        return -1;
    }

    int count = 0;
    while (count < capacity && fgets(line, sizeof(line), file) != NULL) {
        char wall[TRIP_TIME_LEN];
        double lat = 0.0;
        double lon = 0.0;
        long long utc = 0;
        int ms = 0;
        int quality = 0;
        int satellites = 0;
        double distance = 0.0;
        if (sscanf(line, "%31[^,],%lf,%lf,%lld,%d,%d,%d,%lf",
                   wall, &lat, &lon, &utc, &ms, &quality,
                   &satellites, &distance) != 8)
            continue;
        points[count].lat = lat;
        points[count].lon = lon;
        ++count;
    }
    fclose(file);
    return count;
}

int trip_recorder_export_gpx(const char *csv_path, const char *gpx_path)
{
    if (!csv_path || !gpx_path)
        return -1;

    FILE *csv = fopen(csv_path, "r");
    if (!csv)
        return -1;
    FILE *gpx = fopen(gpx_path, "w");
    if (!gpx) {
        fclose(csv);
        return -1;
    }

    char line[256];
    if (!fgets(line, sizeof(line), csv)) {
        fclose(csv);
        fclose(gpx);
        return -1;
    }

    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<gpx version=\"1.1\" creator=\"vehicle_ui\">\n"
          "<trk><name>vehicle trip</name><trkseg>\n", gpx);

    int count = 0;
    while (fgets(line, sizeof(line), csv) != NULL) {
        char wall[TRIP_TIME_LEN];
        double lat = 0.0;
        double lon = 0.0;
        long long utc = 0;
        int ms = 0;
        int quality = 0;
        int satellites = 0;
        double distance = 0.0;
        char gps_date[16] = "-";
        double speed = 0.0;
        int segment = 1;
        const int parsed = sscanf(
            line, "%31[^,],%lf,%lf,%lld,%d,%d,%d,%lf,%15[^,],%lf,%d",
            wall, &lat, &lon, &utc, &ms, &quality,
            &satellites, &distance, gps_date, &speed, &segment);
        if (parsed < 8)
            continue;
        char iso[TRIP_TIME_LEN];
        format_gps_iso(gps_date, utc, iso, sizeof(iso));
        if (iso[0] != '\0') {
            if (fprintf(gpx,
                        "<trkpt lat=\"%.7f\" lon=\"%.7f\"><time>%s</time></trkpt>\n",
                        lat, lon, iso) < 0) {
                fclose(csv);
                fclose(gpx);
                return -1;
            }
        } else {
            if (fprintf(gpx, "<trkpt lat=\"%.7f\" lon=\"%.7f\"></trkpt>\n",
                        lat, lon) < 0) {
                fclose(csv);
                fclose(gpx);
                return -1;
            }
        }
        ++count;
    }

    fputs("</trkseg></trk>\n</gpx>\n", gpx);
    const int write_failed = ferror(gpx);
    fclose(csv);
    if (fclose(gpx) != 0 || write_failed)
        return -1;
    return count;
}

double trip_recorder_distance_km(const TripRecorder *recorder)
{
    return recorder ? recorder->distance_km : 0.0;
}

int trip_recorder_points(const TripRecorder *recorder)
{
    return recorder ? recorder->points : 0;
}

int trip_recorder_is_recording(const TripRecorder *recorder)
{
    return recorder && recorder->recording;
}

const char *trip_recorder_path(const TripRecorder *recorder)
{
    return recorder ? recorder->path : "";
}
