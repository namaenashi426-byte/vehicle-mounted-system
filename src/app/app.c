/* 应用状态汇总：配置、车辆数据、GPS 和告警。
 * 主线程调用 init -> step -> shutdown；GPS 线程通过队列送入定位结果。 */
#include "app/app.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <limits.h>

static AppState global_state = APP_STATE_INIT;
static WarningFlag global_warnings = WARNING_NONE;

static long long gps_age_ms(const AppConfig *app)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return LLONG_MAX;

    /* 单调时钟不受日期调整影响；秒差先转 long long，避免 ARM 32 位乘法溢出。 */
    long long sec = (long long)now.tv_sec - app->last_gps_time.tv_sec;
    long long nsec = (long long)now.tv_nsec - app->last_gps_time.tv_nsec;

    return sec * 1000 + nsec / 1000000;
}

int app_init(AppConfig* app)
{
    if (app == NULL) return -1;

    /* 重置应用状态，GPS 的锁由服务单独初始化。 */
    global_state = APP_STATE_INIT;
    global_warnings = WARNING_NONE;
    memset(app, 0, sizeof(*app));    // 清零结构体

    /* 默认目录属于应用启动职责；settings_load(path) 本身只读取指定路径。
     * 父目录 /opt/vehicle 由部署脚本准备，创建失败时仍尝试加载已有配置。 */
    if (mkdir(SETTINGS_DIR, 0755) != 0 && errno != EEXIST) {
        log_warn("settings directory unavailable; trying existing config", "App");
    }

    /* 缺文件时 load 已填好默认值；首次保存失败不阻止运行。 */
    int file_exist = settings_load(&app->settings, SETTINGS);
    if (file_exist < 0){
        log_err("settings_load failed", "App");
        return -1;
    }
    else if (file_exist == 0) {
        log_warn("settings file not found; using defaults", "App");
        if (settings_save(&app->settings, SETTINGS) != 0) {
            log_warn("default settings could not be saved; running with defaults", "App");
        }
    }
    else log_info("settings loaded", "App");

    /* 重开文件仅供打印，失败不影响已加载的设置；line 在函数末尾释放。 */
    char* line = NULL;     // 读缓冲区
    size_t len = 0;        // getline缓冲区容量
    ssize_t nread;         // 实际读取字节数
    FILE* fp = fopen(SETTINGS, "r");
    if (fp == NULL) {
        log_warn("setttings file open error", "App");
    }
    else {
        log_info("Settings Information Start:", "App");
        while((nread = getline(&line, &len, fp)) > 0) {
            /* 文件内容是数据，格式串必须固定；例如配置注释里也可能含 '%'。 */
            if (nread != 0) printf("%s", line);
        }
        if (ferror(fp)) log_warn("settings dump read failed", "App");
        fclose(fp);                  // 只关闭确实打开的流，不跨到 GPS 初始化以后
        log_info("Settings Information End", "App");
    }
    
    /* GPS 可选，启动失败时仪表和媒体仍可运行。 */
    if (gps_service_start(&app->gps, GPS_SERIAL) != GPS_NORMAL) {
        log_warn("gps_service_start failed", "App");
    }

    /*应用初始化完成*/
    free(line);
    log_info("app init", NULL);
    return 0;
}

int app_step(AppConfig* app)
{
    if (global_state == APP_STATE_SHUTDOWN || global_state == APP_STATE_FAULT){
        log_warn("rejected: invalid state", "App");
        return -1;
    }
    if (app == NULL) {
        global_state = APP_STATE_FAULT;
        log_err("failed: app is NULL", "App");
        return -1;
    }

    /*读仪表数据*/
    if (vehicle_data_read(&app->vehicle_data) != 0 || app->vehicle_data.valid == 0){
        global_state = APP_STATE_FAULT;
        log_err("failed: vehicle data invalid", "App");
        return -1;
    }

    /* 每次从队头取一条；gps_updated 表示有新报文，fix.valid 才表示定位有效。
     * 超过 2 秒无新报文就让定位过期。 */
    app->gps_updated = 0;            // 标志清零
    if (gps_service_get(&app->gps, &app->fix) == DATA_GET) {
        app->gps_updated = 1;        // 取到新数据
        clock_gettime(CLOCK_MONOTONIC, &app->last_gps_time);
    }
    if (!app->gps_updated && gps_age_ms(app) > 2000) {
        app->fix.valid = 0;          // 不再把 2s 前的旧定位当有效
    }
    
    if (global_state != APP_STATE_RUNNING){
        global_state = APP_STATE_RUNNING;
        log_info("app state -> RUNNING", "App");
    }

    global_warnings = vehicle_warnings(&app->vehicle_data);

    // log_debug("vehicle data ok", "App");

    return 0;
}

void app_shutdown(AppConfig* app)
{
    if (app == NULL) return;

    /* 禁止后续更新；即使配置保存失败，也要继续回收 GPS。 */
    global_state = APP_STATE_SHUTDOWN;

    /*保存当前 settings 配置项*/
    if (settings_save(&app->settings, SETTINGS) != 0){
        log_err("settings_save failed", "App");
    }

    /*关闭 GPS 服务*/
    if (app->gps.gps_started) gps_service_stop(&app->gps);

    /*应用关闭完成*/
    log_info("app shutdown", "App");
}

AppState app_get_state(void)
{
    return global_state;
}

const char* app_state_name(AppState state)
{
    switch(state){
        case APP_STATE_INIT:     return "INIT";
        case APP_STATE_RUNNING:  return "RUNNING";
        case APP_STATE_FAULT:    return "FAULT";
        case APP_STATE_SHUTDOWN: return "SHUTDOWN";
        default:                 return "UNKNOWN";
    }
}

unsigned int app_get_warnings(void)
{
    return global_warnings;
}

const char* app_warnings_parse(WarningFlag flag)
{
    /* 主线程使用静态缓冲区，仅在告警变化时记日志；下次调用会覆盖返回内容。 */
    static char warn_buf[64] = "";    // 静态对象，生命周期直到程序结束
    char warn_old[64] = "";
    if (warn_buf[0] != '\0') strcpy(warn_old, warn_buf);
    warn_buf[0] = '\0';               // 静态对象每次调用应清空

    if (flag == WARNING_NONE){
        strcat(warn_buf, "NONE");
        if (strcmp(warn_buf, warn_old) != 0) {
            log_info(warn_buf, "Vehicle Warning");
        }
        return warn_buf;
    }

    if (flag & WARNING_OVERSPEED){
        strcat(warn_buf, "OVERSPEED ");
    }
    if (flag & WARNING_COOLANT_HIGH){
        strcat(warn_buf, "COOLANT_HIGH ");
    }
    if (flag & WARNING_LOW_FUEL){
        strcat(warn_buf, "LOW_FUEL ");
    }
    if (flag & WARNING_RPM_HIGH){
        strcat(warn_buf, "RPM_HIGH ");
    }
    if (strcmp(warn_buf, warn_old) != 0) {
            log_info(warn_buf, "Vehicle Warning");
    }
    return warn_buf;
}
