/* WM8960 音量适配：查找控件、换算百分比，并在写入失败时恢复旧值。
 * 调用链：audio_mixer_apply_volumes -> set_volumes -> prepare_change / apply_changes。
 * Headphone/Speaker 是输出增益，Playback 是公共数字增益；同百分比不等于同响度。 */
#include <string.h>
#include "services/audio_mixer.h"
#include <alsa/asoundlib.h>
#include "services/log.h"

/* 保存三个音量、两个 PCM 开关的逐声道旧值，恢复时保留原有左右差异。
 * elem 随 mixer 关闭而失效，快照只在本次调用内使用。 */
typedef struct {
    snd_mixer_elem_t *elem;
    const char *name;
    int is_switch;
    long target;
    int present[SND_MIXER_SCHN_LAST + 1];
    long previous[SND_MIXER_SCHN_LAST + 1];
} MixerChange;

/* open 创建句柄 -> attach 绑定声卡 -> register 注册简单控件 -> load 读取控件。
 * 失败返回 NULL；成功句柄由调用者 close，open 失败时无须 close。 */
static snd_mixer_t *audio_mixer_open(void)
{
    snd_mixer_t *mixer = NULL;
    int rc = snd_mixer_open(&mixer, 0);
    if (rc < 0) {
        log_err(snd_strerror(rc), "snd_mixer_open");
        return NULL;
    }
    if ((rc = snd_mixer_attach(mixer, CARD_ID)) < 0 ||
        (rc = snd_mixer_selem_register(mixer, NULL, NULL)) < 0 ||
        (rc = snd_mixer_load(mixer)) < 0) {
        log_err(snd_strerror(rc), "mixer initialization");
        snd_mixer_close(mixer);
        return NULL;
    }
    return mixer;
}

/* 名称和 index 共同标识控件；本板选 index=0，找不到返回 NULL。 */
static snd_mixer_elem_t *find_element(snd_mixer_t *mixer, const char *name)
{
    for (snd_mixer_elem_t *elem = snd_mixer_first_elem(mixer);
         elem != NULL; elem = snd_mixer_elem_next(elem)) {
        const char *candidate = snd_mixer_selem_get_name(elem);
        if (candidate != NULL && strcmp(candidate, name) == 0 &&
            snd_mixer_selem_get_index(elem) == 0) return elem;
    }
    return NULL;
}

static int valid_setting(const char *setting)
{
    return setting != NULL && (strcmp(setting, HEADPHONE) == 0 ||
        strcmp(setting, SPEAKER) == 0 || strcmp(setting, PLAYBACK) == 0);
}

/*
 * 写前准备（只读）：检查控件能力 -> 计算目标 -> 保存各声道旧值。
 *   音量：percent 映射到控件刻度。
 *   开关：目标固定为 1，打开 PCM 通路。
 *
 * 返回 0 表示快照完整，-1 表示准备失败；全部控件准备好后才允许写入。
 */
static int prepare_change(snd_mixer_t *mixer, MixerChange *change,
                          const char *name, int is_switch, int percent)
{
    memset(change, 0, sizeof(*change));
    change->name = name;
    change->is_switch = is_switch;
    change->elem = find_element(mixer, name);
    if (change->elem == NULL) goto failed;

    if (is_switch) {
        if (!snd_mixer_selem_has_playback_switch(change->elem)) goto failed;
        change->target = 1;
    } else {
        long min, max;
        if (!snd_mixer_selem_has_playback_volume(change->elem) ||
            snd_mixer_selem_get_playback_volume_range(change->elem, &min, &max) < 0 ||
            max <= min) goto failed;
        /* 先将偏移量四舍五入再加 min，兼容负刻度；0..127 的 80% 得到 102。
         * 0% 只映射到最小刻度，不等于所有硬件的独立静音开关。 */
        change->target = min + (long)(((long double)max - min) * percent / 100.0L + 0.5L);
    }

    int channels = 0;
    for (int channel = 0; channel <= SND_MIXER_SCHN_LAST; ++channel) {
        snd_mixer_selem_channel_id_t id = (snd_mixer_selem_channel_id_t)channel;
        if (!snd_mixer_selem_has_playback_channel(change->elem, id)) continue;
        if (is_switch) {
            int value;
            if (snd_mixer_selem_get_playback_switch(change->elem, id, &value) < 0) goto failed;
            change->previous[channel] = value;
        } else if (snd_mixer_selem_get_playback_volume(change->elem, id,
                                                       &change->previous[channel]) < 0) goto failed;
        change->present[channel] = 1;
        ++channels;
    }
    if (channels == 0) goto failed;
    return 0;

failed:
    log_err("control missing, unreadable, or unsupported", name);
    return -1;
}

/*
 * 顺序写入，失败后逆序恢复，不能保证跨控件的瞬时原子性。
 * 注意：set_all 报错前可能已改了部分声道，失败的控件也必须恢复；
 *       某次恢复失败后仍继续尝试其余声道。
 *
 * 返回：0 全部成功；-1 写入失败但已恢复；-2 恢复不完整，硬件状态不确定。
 */
static int apply_changes(MixerChange *changes, int count)
{
    for (int i = 0; i < count; ++i) {
        MixerChange *change = &changes[i];
        int rc = change->is_switch ?
            snd_mixer_selem_set_playback_switch_all(change->elem, (int)change->target) :
            snd_mixer_selem_set_playback_volume_all(change->elem, change->target);
        if (rc >= 0) continue;
        log_err(snd_strerror(rc), change->name);

        int restored = 1;
        for (int j = i; j >= 0; --j) {
            MixerChange *old = &changes[j];
            for (int channel = 0; channel <= SND_MIXER_SCHN_LAST; ++channel) {
                if (!old->present[channel]) continue;
                snd_mixer_selem_channel_id_t id = (snd_mixer_selem_channel_id_t)channel;
                int restore_rc = old->is_switch ?
                    snd_mixer_selem_set_playback_switch(old->elem, id, (int)old->previous[channel]) :
                    snd_mixer_selem_set_playback_volume(old->elem, id, old->previous[channel]);
                if (restore_rc < 0) {
                    restored = 0;
                    log_err(snd_strerror(restore_rc), old->name);
                }
            }
        }
        return restored ? AUDIO_MIXER_ERROR : AUDIO_MIXER_STATE_UNKNOWN;
    }
    return AUDIO_MIXER_OK;
}

/* 一次会话完成快照、音量设置和 PCM 开通；音量先写，通路后开。
 * 快照不能隔离外部调音程序的并发写入，调用期间应避免其它程序操作这些控件。 */
static int set_volumes(const char *const *names, const int *percents, int count)
{
    snd_mixer_t *mixer = audio_mixer_open();
    if (mixer == NULL) return AUDIO_MIXER_ERROR;
    MixerChange changes[5];
    int result = AUDIO_MIXER_ERROR;
    for (int i = 0; i < count; ++i) {
        if (prepare_change(mixer, &changes[i], names[i], 0, percents[i]) != 0) goto done;
    }
    if (prepare_change(mixer, &changes[count], PCM_L, 1, 0) != 0 ||
        prepare_change(mixer, &changes[count + 1], PCM_R, 1, 0) != 0) goto done;
    result = apply_changes(changes, count + 2);
done:
    snd_mixer_close(mixer);
    return result;
}

int audio_mixer_apply_volumes(int playback_percent, int output_percent)
{
    if (playback_percent < 0 || playback_percent > 100 ||
        output_percent < 0 || output_percent > 100) return AUDIO_MIXER_ERROR;
    const char *names[] = { HEADPHONE, SPEAKER, PLAYBACK };
    const int percents[] = { output_percent, output_percent, playback_percent };
    return set_volumes(names, percents, 3);
}

int audio_mixer_set_volume(int percent, const char *setting)
{
    if (percent < 0 || percent > 100 || !valid_setting(setting)) return AUDIO_MIXER_ERROR;
    return set_volumes(&setting, &percent, 1);
}

/* 只读第一个有效声道并换算百分比，不改变音量或 PCM 开关。 */
long audio_mixer_get_volume(const char *setting)
{
    if (!valid_setting(setting)) return -1;
    snd_mixer_t *mixer = audio_mixer_open();
    if (mixer == NULL) return -1;
    snd_mixer_elem_t *elem = find_element(mixer, setting);
    long result = -1, min, max;
    if (elem != NULL && snd_mixer_selem_has_playback_volume(elem) &&
        snd_mixer_selem_get_playback_volume_range(elem, &min, &max) >= 0 && max > min) {
        for (int channel = 0; channel <= SND_MIXER_SCHN_LAST; ++channel) {
            snd_mixer_selem_channel_id_t id = (snd_mixer_selem_channel_id_t)channel;
            if (!snd_mixer_selem_has_playback_channel(elem, id)) continue;
            long value;
            if (snd_mixer_selem_get_playback_volume(elem, id, &value) >= 0 &&
                value >= min && value <= max) {
                result = (long)(((long double)value - min) * 100.0L /
                                 ((long double)max - min) + 0.5L);
            }
            break;
        }
    }
    snd_mixer_close(mixer);
    return result;
}
