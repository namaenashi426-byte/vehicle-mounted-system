/* 按级别过滤，输出到 stderr；日志文件由运行脚本重定向。 */
#include "services/log.h"
#include <stdio.h>

static LogLevel global_level = LOG_LEVEL_INFO;    // 默认日志级别为 INFO

static const char* level_name(LogLevel level)
{
    switch (level) {
    case LOG_LEVEL_DEBUG: return "DEBUG";
    case LOG_LEVEL_INFO:  return "INFO";
    case LOG_LEVEL_WARN:  return "WARN";
    case LOG_LEVEL_ERR:   return "ERROR";
    default:              return "UNKNOWN";
    }
}

void log_set_level(LogLevel level)
{
    if (level < LOG_LEVEL_DEBUG || level > LOG_LEVEL_ERR) {
        return;
    }
    global_level = level;
}

LogLevel log_get_level(void)
{
    return global_level;
}

void log_message(LogLevel level, const char *message, const char* log_prefix)
{
    /* message 是文本数据，不是 printf 格式串，包含 % 也会原样输出。
     * prefix 非空就显示模块名，传 NULL 才显示 DEBUG/INFO/WARN/ERROR。 */
    if(message == NULL) return;

    if(level < global_level) return;

    fprintf(stderr, "[%s]: %s\n", (log_prefix != NULL) ? log_prefix: level_name(level), message);
}

void log_debug(const char *message, const char* log_prefix)
{
    log_message(LOG_LEVEL_DEBUG, message, log_prefix);
}

void log_info(const char *message, const char* log_prefix)
{
    log_message(LOG_LEVEL_INFO, message, log_prefix);
}

void log_warn(const char *message, const char* log_prefix)
{
    log_message(LOG_LEVEL_WARN, message, log_prefix);
}

void log_err(const char *message, const char* log_prefix)
{
    log_message(LOG_LEVEL_ERR, message, log_prefix);
}
