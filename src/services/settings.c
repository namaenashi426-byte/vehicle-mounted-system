/* key=value 配置：load 读取，link_output_volumes 整理联动音量，save 替换保存。 */
#define _POSIX_C_SOURCE 200809L
#include "services/settings.h"
#include "services/log.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

static void settings_init(Settings *s)
{
    if(s == NULL) return;

    /* 缺文件、缺项或非法项均保留默认值；两路输出默认相同，Playback 独立。 */
    s->volume_playback = 100;
    s->volume_headphone = DEFAULT_VOLUME;
    s->volume_speaker = DEFAULT_VOLUME;
    s->brightness = DEFAULT_BRIGHTNESS;
    s->units_speed = DEFAULT_UNITS_SPEED;

}

int settings_load(Settings *s, const char *path)
{
    if(s == NULL || path == NULL || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }

    /*加载默认配置值*/
    settings_init(s);

    FILE* fp = fopen(path, "r");
    if(fp == NULL){

        /*文件不存在*/
        if(errno == ENOENT){
            return 0;
        }

        /*其他错误*/
        else{
            perror("fopen read");
            return -1;
        }
    }

    /* getline 自动分配/扩展 line；结束后 free，用 ferror 区分 EOF 与读取失败。 */
    char* line = NULL;     // 读缓冲区
    size_t len = 0;        // 缓冲区容量，不是本行长度
    ssize_t nread;         // 实际读取字节数
    int legacy_volume = -1;
    int headphone_seen = 0;
    while((nread = getline(&line, &len, fp)) > 0){

        /*去除换行符：\r、\n、\r\n*/
        while (nread > 0 && (line[nread - 1] == '\n' || line[nread - 1] == '\r')) {
            line[--nread] = '\0';
        }

        /*去除空行和注释行*/
        if(line[0] == '\0' || line[0] == '#'){
            continue;
        }

        /* 用首个 '=' 原地切出 key/value，两者均指向 line；此格式不额外去除空格。 */
        char* match = strchr(line, '=');
        if(match == NULL) continue;    // 无匹配则跳过
        *match = '\0';                 // 等号位置改为终止符，会同时改变 line
        char* key = line;              // 此时 line 即对应设置名
        char* value = match + 1;       // 等号后对应设置值

        /* 旧 volume 兼容为耳机音量，暂存到循环结束后再决定。
         * 新 volume_headphone 只要有效，就优先于旧键，不受行顺序影响。 */
        if (strcmp(key, "volume") == 0) {
            char *end = NULL;
            long v = strtol(value, &end, 10);
            if (end != value && *end == '\0' && v >= 0 && v <= 100) legacy_volume = (int)v;
        }

        /*读取音量*/
        if(strcmp(key, "volume_playback") == 0){
            char* end = NULL;          // 字符串转换记录指针
            long v = strtol(value, &end, 10);

            /* 至少读到数字、无多余尾字符且在范围内，才覆盖默认值；以下各项同理。 */
            if(end != value && *end == '\0' && v >= 0 && v <= 100){
                s->volume_playback = v;
            }
        }
        if(strcmp(key, "volume_headphone") == 0){
            char* end = NULL;          // 字符串转换记录指针
            long v = strtol(value, &end, 10);

            if(end != value && *end == '\0' && v >= 0 && v <= 100){
                s->volume_headphone = v;
                headphone_seen = 1;
            }
        }
        if(strcmp(key, "volume_speaker") == 0){
            char* end = NULL;          // 字符串转换记录指针
            long v = strtol(value, &end, 10);

            if(end != value && *end == '\0' && v >= 0 && v <= 100){
                s->volume_speaker = v;
            }
        }

        /*读取亮度*/
        if(strcmp(key, "brightness") == 0){
            char* end = NULL;
            long v = strtol(value, &end, 10);
            if(end != value && *end == '\0' && v >= 0 && v <= 100){
                s->brightness = v;
            }
        }

        /*读取速度单位制*/
        if(strcmp(key, "units_speed") == 0){
            char* end = NULL;
            long v = strtol(value, &end, 10);
            if(end != value && *end == '\0' && v >= 0 && v <= 1){
                s->units_speed = v;
            }
        }
    }

    /* 清理前保留读取错误；旧 volume 仅在没有有效新键时生效。 */
    const int read_failed = ferror(fp);
    const int read_errno = errno;
    free(line);
    const int close_failed = fclose(fp) != 0;
    if (read_failed || close_failed) {
        if (read_failed) errno = read_errno ? read_errno : EIO;
        return -1;
    }
    if (!headphone_seen && legacy_volume >= 0) s->volume_headphone = legacy_volume;
    return 1;
}

static int settings_valid(const Settings *s)
{
    return s != NULL &&
        s->volume_playback >= 0 && s->volume_playback <= 100 &&
        s->volume_headphone >= 0 && s->volume_headphone <= 100 &&
        s->volume_speaker >= 0 && s->volume_speaker <= 100 &&
        s->brightness >= 0 && s->brightness <= 100 &&
        (s->units_speed == 0 || s->units_speed == 1);
}

/* 首次写声卡前统一旧音量，取较小值，避免启动时突然调高某一路。
 * 只改内存；非法配置原样保留并返回 -1。 */
int settings_link_output_volumes(Settings *s)
{
    if (!settings_valid(s)) return -1;
    const int volume = s->volume_headphone < s->volume_speaker ?
                      s->volume_headphone : s->volume_speaker;
    s->volume_headphone = volume;
    s->volume_speaker = volume;
    return volume;
}

int settings_save(const Settings *s, const char *path)
{
    /* 整体校验通过后才创建临时文件。 */
    if (!settings_valid(s) || path == NULL || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }

    /* failed 分支统一回收资源；fd/标志分别记录资源是否已取得或已交接。 */
    const size_t length = strlen(path);
    char *temporary = malloc(length + sizeof(".tmp.XXXXXX"));
    char *directory = malloc(length + 2);
    int directory_fd = -1;
    int temporary_fd = -1;
    int temporary_created = 0;
    FILE *fp = NULL;
    if (temporary == NULL || directory == NULL) {
        errno = ENOMEM;
        goto failed;
    }
    snprintf(temporary, length + sizeof(".tmp.XXXXXX"), "%s.tmp.XXXXXX", path);
    const char *slash = strrchr(path, '/');
    if (slash == NULL) strcpy(directory, ".");
    else {
        const size_t directory_length = slash == path ? 1 : (size_t)(slash - path);
        memcpy(directory, path, directory_length);
        directory[directory_length] = '\0';
    }

    /* 同目录临时文件供 rename 原子替换；保留旧权限，新文件默认 0644。 */
    directory_fd = open(directory, O_RDONLY | O_DIRECTORY);
    if (directory_fd < 0) goto failed;
    struct stat old_stat;
    mode_t mode = 0644;
    if (stat(path, &old_stat) == 0) mode = old_stat.st_mode & 0777;
    else if (errno != ENOENT) goto failed;

    temporary_fd = mkstemp(temporary);
    if (temporary_fd < 0) goto failed;
    temporary_created = 1;
    if (fchmod(temporary_fd, mode) != 0) goto failed;
    fp = fdopen(temporary_fd, "w");
    if (fp == NULL) goto failed;
    temporary_fd = -1;               // fdopen 成功后只由 fclose 关闭，避免 double close

    /* 输出完整内容后，fflush 送出库缓冲，fsync 请求同步文件数据。 */
    if (fprintf(fp,
            "volume_playback=%d\nvolume_headphone=%d\nvolume_speaker=%d\n"
            "brightness=%d\nunits_speed=%d\n",
            s->volume_playback, s->volume_headphone, s->volume_speaker,
            s->brightness, s->units_speed) < 0) goto failed;
    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) goto failed;
    const int close_result = fclose(fp);
    fp = NULL;                       // fclose 失败后也不能再次使用这个 FILE
    if (close_result != 0) goto failed;
    if (rename(temporary, path) != 0) goto failed;
    temporary_created = 0;           // 原临时路径已成为正式配置，不能再删除目标

    /* rename 后新文件已可见，再同步目录项。
     * 此处失败表示持久性未确认，不能再按“旧文件未动”处理。 */
    if (fsync(directory_fd) != 0) goto failed;
    close(directory_fd);
    free(directory);
    free(temporary);
    return 0;

failed:
    {
        /* 只删尚未 rename 的临时文件；保留原 errno，避免清理覆盖失败原因。 */
        const int saved_errno = errno ? errno : EIO;
        if (fp != NULL) fclose(fp);
        else if (temporary_fd >= 0) close(temporary_fd);
        if (temporary_created) unlink(temporary);
        if (directory_fd >= 0) close(directory_fd);
        free(directory);
        free(temporary);
        errno = saved_errno;         // 清理不能覆盖原来的错误原因
        return -1;
    }
}
