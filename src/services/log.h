#ifndef LOG_H
#define LOG_H

#include <stddef.h>

typedef enum {
    LOG_LEVEL_DEBUG,    // 调试详情，严重程度最低
    LOG_LEVEL_INFO,     // 普通日志
    LOG_LEVEL_WARN,     // 警告日志
    LOG_LEVEL_ERR       // 错误日志
} LogLevel;

/* 设置输出门槛，如 INFO 会过滤 DEBUG；非法值忽略，在线程启动前设置。 */
void log_set_level(LogLevel level);
LogLevel log_get_level(void);

/* message=NULL 不输出；log_prefix=NULL 使用级别名。 */
void log_message(LogLevel level, const char *message, const char* log_prefix);
void log_debug(const char *message, const char* log_prefix);
void log_info(const char *message, const char* log_prefix);
void log_warn(const char *message, const char* log_prefix);
void log_err(const char *message, const char* log_prefix);

#endif
