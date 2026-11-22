#define _GNU_SOURCE
#include "test_common.h"
#include "app/app.h"
#include <sys/stat.h>
#include <unistd.h>

static int read_opens = 0;
static int fail_second_read = 0;
static int null_closes = 0;
FILE *__real_fopen(const char *path, const char *mode);
int __real_fclose(FILE *fp);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (strcmp(path, SETTINGS) == 0 && strcmp(mode, "r") == 0) {
        ++read_opens;
        if (fail_second_read && read_opens == 2) { errno = ENOENT; return NULL; }
    }
    return __real_fopen(path, mode);
}
int __wrap_fclose(FILE *fp)
{
    if (fp == NULL) { ++null_closes; errno = EINVAL; return EOF; }
    return __real_fclose(fp);
}

/* 测试替身只替代外部 GPS，不替代应用初始化/配置/输出的实际实现。 */
int gps_service_start(GpsService *gps, const char *device)
{
    (void)device;
    gps->gps_started = 0;
    gps->running = 0;
    gps->fd = -1;
    return GPS_EXIT;
}
int gps_service_get(GpsService *gps, GpsFix *out)
{
    (void)gps;
    (void)out;
    return DATA_NOT_GET;
}
void gps_service_stop(GpsService *gps) { (void)gps; }

int main(void)
{
    CHECK(mkdir(SETTINGS_DIR, 0755) == 0 || errno == EEXIST);
    FILE *config = fopen(SETTINGS, "w");
    CHECK(config != NULL);
    CHECK(fputs("# literal 100%%\nvolume_headphone=65\n", config) >= 0);
    CHECK(fclose(config) == 0);

    FILE *capture = tmpfile();
    CHECK(capture != NULL);
    const int saved_stdout = dup(STDOUT_FILENO);
    CHECK(saved_stdout >= 0);
    fflush(stdout);
    CHECK(dup2(fileno(capture), STDOUT_FILENO) >= 0);
    AppConfig app;
    CHECK(app_init(&app) == 0 && app.settings.volume_headphone == 65);
    fflush(stdout);
    CHECK(dup2(saved_stdout, STDOUT_FILENO) >= 0);
    close(saved_stdout);
    rewind(capture);
    char output[1024];
    const size_t length = fread(output, 1, sizeof(output) - 1, capture);
    output[length] = '\0';
    CHECK(strstr(output, "# literal 100%%") != NULL);
    fclose(capture);
    CHECK(app_step(&app) == 0 && !app.fix.valid);
    app_shutdown(&app);

    /* 模拟 load 成功后，诊断性重开遇到文件消失；应用仍可用且不 fclose(NULL)。 */
    read_opens = 0;
    fail_second_read = 1;
    CHECK(app_init(&app) == 0);
    CHECK(read_opens == 2 && null_closes == 0);
    fail_second_read = 0;
    app_shutdown(&app);

    /* 缺失配置使用默认值并首次保存，GPS 缺失不阻塞应用。 */
    CHECK(unlink(SETTINGS) == 0);
    CHECK(app_init(&app) == 0 && app.settings.volume_headphone == DEFAULT_VOLUME);
    CHECK(access(SETTINGS, F_OK) == 0);
    app_shutdown(&app);
    CHECK(unlink(SETTINGS) == 0 && rmdir(SETTINGS_DIR) == 0);
    CHECK(null_closes == 0);
    printf("PASS app_startup: %d checks; literal percent and reopen failure covered\n", checks);
    return 0;
}
