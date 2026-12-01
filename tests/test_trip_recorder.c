#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "services/trip_recorder.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static int count_lines(const char *path)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return -1;
    int lines = 0;
    int c;
    while ((c = fgetc(file)) != EOF) {
        if (c == '\n')
            ++lines;
    }
    fclose(file);
    return lines;
}

int main(void)
{
    char dir[] = "/tmp/trip-recorder-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);

    TripRecorder recorder;
    CHECK(trip_recorder_open(&recorder, dir) == 0);
    CHECK(trip_recorder_is_recording(&recorder));
    CHECK(strstr(trip_recorder_path(&recorder), "trip_") != NULL);

    GpsFix fix = {0};
    fix.valid = 1;
    fix.fix_quality = 1;
    fix.satellites = 8;
    fix.lat = 39.9042;
    fix.lon = 116.4074;
    fix.utc_time = 123519;
    fix.has_date = 1;
    fix.year = 2026;
    fix.month = 3;
    fix.day = 23;
    CHECK(trip_recorder_add(&recorder, &fix) == 1);

    /* 同一位置漂移不足 1m：不重复写点。 */
    fix.lat += 0.000001;
    CHECK(trip_recorder_add(&recorder, &fix) == 0);

    /* 约 1.1km 的第二个点。 */
    fix.lat = 39.9142;
    fix.lon = 116.4074;
    CHECK(trip_recorder_add(&recorder, &fix) == 1);

    /* 无 fix 不写入。 */
    fix.valid = 0;
    CHECK(trip_recorder_add(&recorder, &fix) == 0);

    CHECK(trip_recorder_points(&recorder) == 2);
    CHECK(trip_recorder_distance_km(&recorder) > 1.0);
    CHECK(trip_recorder_distance_km(&recorder) < 1.2);

    const char *path = trip_recorder_path(&recorder);
    char saved_path[TRIP_RECORDER_PATH_LEN];
    snprintf(saved_path, sizeof(saved_path), "%s", path);
    CHECK(count_lines(path) == 3);   /* header + 2 points */
    trip_recorder_close(&recorder);
    CHECK(!trip_recorder_is_recording(&recorder));
    CHECK(count_lines(path) == 3);

    /* 重启后应续写同一文件并恢复累计值，而不是归零或新建。 */
    TripRecorder resumed;
    CHECK(trip_recorder_open(&resumed, dir) == 0);
    CHECK(strcmp(trip_recorder_path(&resumed), saved_path) == 0);
    CHECK(trip_recorder_points(&resumed) == 2);
    CHECK(trip_recorder_distance_km(&resumed) > 1.0);
    fix.valid = 1;
    fix.lat = 39.9242;
    CHECK(trip_recorder_add(&resumed, &fix) == 1);
    CHECK(trip_recorder_points(&resumed) == 3);
    trip_recorder_close(&resumed);
    CHECK(count_lines(saved_path) == 4);

    TripRecorder fresh;
    CHECK(trip_recorder_start_new(&fresh, dir) == 0);
    CHECK(strcmp(trip_recorder_path(&fresh), saved_path) != 0);
    CHECK(trip_recorder_points(&fresh) == 0);
    CHECK(trip_recorder_distance_km(&fresh) == 0.0);
    fix.lat = 39.9342;
    CHECK(trip_recorder_add(&fresh, &fix) == 1);
    CHECK(trip_recorder_points(&fresh) == 1);
    trip_recorder_close(&fresh);

    TripRecorder quality;
    CHECK(trip_recorder_start_new(&quality, dir) == 0);
    fix.valid = 1;
    fix.satellites = 8;
    fix.lat = 39.9042;
    fix.lon = 116.4074;
    CHECK(trip_recorder_add(&quality, &fix) == 1);
    fix.satellites = 2;
    CHECK(trip_recorder_add(&quality, &fix) == 0);
    fix.satellites = 8;
    fix.lat = 39.9242;   /* 约 2.2km 跳变，应断段且不累计 */
    CHECK(trip_recorder_add(&quality, &fix) == 1);
    CHECK(trip_recorder_points(&quality) == 2);
    CHECK(trip_recorder_distance_km(&quality) < 0.001);
    const char *quality_path = trip_recorder_path(&quality);
    trip_recorder_close(&quality);
    TripSummary quality_summary;
    CHECK(trip_recorder_read_summary(quality_path, &quality_summary) == 0);
    CHECK(quality_summary.segments >= 2);

    TripSummary summary;
    CHECK(trip_recorder_read_summary(saved_path, &summary) == 0);
    CHECK(summary.points == 3);
    CHECK(summary.distance_km > 2.0);
    CHECK(summary.first_wall[0] != '\0');
    CHECK(summary.last_wall[0] != '\0');
    CHECK(strstr(summary.first_gps, "2026-03-23") != NULL);
    CHECK(strstr(summary.last_gps, "UTC") != NULL);

    TripPoint points[8];
    CHECK(trip_recorder_load_points(saved_path, points, 8) == 3);
    CHECK(points[0].lat > 39.8 && points[0].lat < 40.0);
    CHECK(points[2].lat > points[0].lat);
    CHECK(trip_recorder_load_points(saved_path, points, 2) == 2);

    char gpx_path[TRIP_RECORDER_PATH_LEN];
    snprintf(gpx_path, sizeof(gpx_path), "%s/export.gpx", dir);
    CHECK(trip_recorder_export_gpx(saved_path, gpx_path) == 3);
    FILE *gpx = fopen(gpx_path, "r");
    CHECK(gpx != NULL);
    char gpx_data[4096];
    const size_t gpx_len = fread(gpx_data, 1, sizeof(gpx_data) - 1, gpx);
    gpx_data[gpx_len] = '\0';
    fclose(gpx);
    CHECK(strstr(gpx_data, "<trkpt") != NULL);
    CHECK(strstr(gpx_data, "<time>2026-03-23T12:35:19Z</time>") != NULL);
    CHECK(strstr(gpx_data, "</gpx>") != NULL);

    char command[512];
    snprintf(command, sizeof(command), "rm -rf '%s'", dir);
    CHECK(system(command) == 0);
    return 0;
}
