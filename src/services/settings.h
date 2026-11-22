#ifndef SETTINGS_H
#define SETTINGS_H

#include <stddef.h>

typedef struct {
    int volume_playback;    // 数字播放增益 0..100
    int volume_headphone;   // 耳机音量 0..100
    int volume_speaker;     // 扬声器音量 0..100
    int brightness;         // 亮度 0~100
    int units_speed;        // 速度单位制 1=km/h, 0=mph
} Settings;

/* 板端默认路径，测试可在编译时覆盖。 */
#ifndef SETTINGS_DIR
#define SETTINGS_DIR  "/opt/vehicle/config"
#endif
#ifndef SETTINGS
#define SETTINGS      "/opt/vehicle/config/settings.conf"
#endif

#define DEFAULT_VOLUME     80
#define DEFAULT_BRIGHTNESS 70
#define DEFAULT_UNITS_SPEED 1

/* 只读加载：1=已读取，0=缺文件并使用默认值，-1=错误；错误时不应使用部分结果。
 * 非法行忽略；volume_headphone 优先于旧 volume，不受行序影响。 */
int settings_load(Settings *s, const char *path);

/* 两路音量取较小值，仅改内存；返回共同百分比，非法配置返回 -1。 */
int settings_link_output_volumes(Settings *s);

/* 替换并同步配置：0=成功，-1=失败（见 errno）；父目录须存在。
 * rename 后若目录同步失败，新文件已可见，但持久性未确认。 */
int settings_save(const Settings *s, const char *path);

#endif
