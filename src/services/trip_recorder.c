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
                "wall_time,lat,lon,utc_time,utc_ms,fix_quality,satellites,distance_km,gps_date,speed_kmh\n") < 0 ||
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
        return 0;
    }

    return trip_recorder_start_new(recorder, dir);
}

int trip_recorder_add(TripRecorder *recorder, const GpsFix *fix)
{
    if (!recorder || !fix || !recorder->recording || !recorder->file)
        return -1;
    if (!fix->valid || fix->fix_quality <= 0)
        return 0;
    if (fix->lat < -90.0 || fix->lat > 90.0 ||
        fix->lon < -180.0 || fix->lon > 180.0)
        return 0;

    double delta = 0.0;
    if (recorder->has_last) {
        delta = trip_recorder_haversine_km(
            recorder->last_lat, recorder->last_lon, fix->lat, fix->lon);
        if (delta < TRIP_MIN_MOVE_KM)
            return 0;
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

    if (fprintf(recorder->file, "%s,%.7f,%.7f,%lld,%d,%d,%d,%.6f,%s,%.3f\n",
                wall, fix->lat, fix->lon, fix->utc_time,
                fix->utc_millisecond, fix->fix_quality, fix->satellites,
                recorder->distance_km + delta, gps_date, fix->speed_kmh) < 0 ||
        fflush(recorder->file) != 0) {
        recorder->recording = 0;
        return -1;
    }

    recorder->distance_km += delta;
    recorder->last_lat = fix->lat;
    recorder->last_lon = fix->lon;
    recorder->has_last = 1;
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

    while (fgets(line, sizeof(line), file) != NULL) {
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
        if (summary->points == 0)
            snprintf(summary->first_wall, sizeof(summary->first_wall), "%s", wall);
        snprintf(summary->last_wall, sizeof(summary->last_wall), "%s", wall);
        summary->distance_km = distance;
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
        if (sscanf(line, "%31[^,],%lf,%lf,%lld,%d,%d,%d,%lf",
                   wall, &lat, &lon, &utc, &ms, &quality,
                   &satellites, &distance) != 8)
            continue;
        if (fprintf(gpx, "<trkpt lat=\"%.7f\" lon=\"%.7f\"></trkpt>\n",
                    lat, lon) < 0) {
            fclose(csv);
            fclose(gpx);
            return -1;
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
