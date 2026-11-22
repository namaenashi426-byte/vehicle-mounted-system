#ifndef AUDIO_MIXER_H
#define AUDIO_MIXER_H

/* WM8960 的 ALSA 控件名称，使用 index=0。 */
#define CARD_ID   "hw:0"
#define HEADPHONE "Headphone"
#define SPEAKER   "Speaker"
#define PLAYBACK  "Playback"
#define PCM_L     "Left Output Mixer PCM"
#define PCM_R     "Right Output Mixer PCM"

enum {
    AUDIO_MIXER_OK = 0,
    AUDIO_MIXER_ERROR = -1,          // 未开始写入，或写入失败后已恢复
    AUDIO_MIXER_STATE_UNKNOWN = -2   // 写入失败，且旧值恢复不完整
};

/* 联动设置：playback_percent 为数字增益，output_percent 同时用于耳机和扬声器，均为 0..100。
 * 逐项写入，失败尽力恢复；返回 AUDIO_MIXER_*。调用须串行，避免其它程序同时调音。
 * 设置操作会打开左右 PCM 通路。 */
int audio_mixer_apply_volumes(int playback_percent, int output_percent);

/* 单独设置 HEADPHONE/SPEAKER/PLAYBACK；percent 为 0..100，返回值及通路处理同上。 */
int audio_mixer_set_volume(int percent, const char *setting);

/* 只读：返回指定控件第一个有效声道的近似百分比（0..100），失败返回 -1。 */
long audio_mixer_get_volume(const char *setting);

#endif
