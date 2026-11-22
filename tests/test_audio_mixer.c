/* 运行真实 audio_mixer.c，用内存控件代替声卡。
 * 重点验证两路联动的错误路径：控件缺失、半写入失败、恢复失败、PCM 开关恢复。
 * 这些替身不会出现在板端二进制中，也不会读取 /dev/snd。 */
#include "test_common.h"
#include "services/audio_mixer.h"
#include <alsa/asoundlib.h>
#include <errno.h>
#include <string.h>

struct _snd_mixer { int unused; };
struct _snd_mixer_elem {
    const char *name;
    unsigned int index;
    int volume, playback_switch;
    int channel[2];
    long min, max, value[2];
    int enabled[2];
};
static snd_mixer_t mixer;
static snd_mixer_elem_t elements[6], original[6];
static int opens, closes, writes, restores;
static int fail_init, fail_write, fail_restore, fail_read, empty;

static void reset(void)
{
    memset(elements, 0, sizeof(elements));
    const char *names[] = { HEADPHONE, HEADPHONE, SPEAKER, PLAYBACK, PCM_L, PCM_R };
    for (int i = 0; i < 6; ++i) {
        elements[i].name = names[i];
        elements[i].index = i == 0 ? 1 : 0;  // 同名 index=1 不能被误改
        elements[i].volume = i < 4;
        elements[i].playback_switch = i >= 4;
        elements[i].channel[0] = elements[i].channel[1] = 1;
        elements[i].max = i == 3 ? 255 : 127;
        elements[i].value[0] = 30 + i;
        elements[i].value[1] = 40 + i;         // 左右不同，检验逐声道恢复
        elements[i].enabled[0] = 0;
        elements[i].enabled[1] = 1;
    }
    memcpy(original, elements, sizeof(elements));
    opens = closes = writes = restores = 0;
    fail_init = fail_write = fail_restore = fail_read = empty = 0;
}

int snd_mixer_open(snd_mixer_t **out, int mode)
{ (void)mode; ++opens; if (fail_init == 1) return -EIO; *out = &mixer; return 0; }
int snd_mixer_attach(snd_mixer_t *m, const char *name)
{ CHECK(m == &mixer && strcmp(name, CARD_ID) == 0); return fail_init == 2 ? -EIO : 0; }
int snd_mixer_selem_register(snd_mixer_t *m, struct snd_mixer_selem_regopt *o, snd_mixer_class_t **c)
{ (void)m; (void)o; (void)c; return fail_init == 3 ? -EIO : 0; }
int snd_mixer_load(snd_mixer_t *m)
{ (void)m; return fail_init == 4 ? -EIO : 0; }
int snd_mixer_close(snd_mixer_t *m)
{ CHECK(m == &mixer); ++closes; return 0; }
snd_mixer_elem_t *snd_mixer_first_elem(snd_mixer_t *m)
{ (void)m; return empty ? NULL : elements; }
snd_mixer_elem_t *snd_mixer_elem_next(snd_mixer_elem_t *e)
{ return e == &elements[5] ? NULL : e + 1; }
const char *snd_mixer_selem_get_name(snd_mixer_elem_t *e) { return e->name; }
unsigned int snd_mixer_selem_get_index(snd_mixer_elem_t *e) { return e->index; }
int snd_mixer_selem_has_playback_volume(snd_mixer_elem_t *e) { return e->volume; }
int snd_mixer_selem_has_playback_switch(snd_mixer_elem_t *e) { return e->playback_switch; }
int snd_mixer_selem_has_playback_channel(snd_mixer_elem_t *e, snd_mixer_selem_channel_id_t c)
{ return c < 2 && e->channel[c]; }
int snd_mixer_selem_get_playback_volume_range(snd_mixer_elem_t *e, long *min, long *max)
{ *min = e->min; *max = e->max; return fail_read ? -EIO : 0; }
int snd_mixer_selem_get_playback_volume(snd_mixer_elem_t *e, snd_mixer_selem_channel_id_t c, long *v)
{ *v = e->value[c]; return fail_read ? -EIO : 0; }
int snd_mixer_selem_get_playback_switch(snd_mixer_elem_t *e, snd_mixer_selem_channel_id_t c, int *v)
{ *v = e->enabled[c]; return fail_read ? -EIO : 0; }

/* 模拟 all 调用已经写了一个声道，才从驱动收到错误；不能假定失败就是完全没写。 */
int snd_mixer_selem_set_playback_volume_all(snd_mixer_elem_t *e, long v)
{
    ++writes;
    for (int c = 0; c < 2; ++c) if (e->channel[c]) {
        e->value[c] = v;
        if (writes == fail_write) return -EIO;
    }
    return 0;
}
int snd_mixer_selem_set_playback_switch_all(snd_mixer_elem_t *e, int v)
{
    ++writes;
    for (int c = 0; c < 2; ++c) if (e->channel[c]) {
        e->enabled[c] = v;
        if (writes == fail_write) return -EIO;
    }
    return 0;
}
int snd_mixer_selem_set_playback_volume(snd_mixer_elem_t *e, snd_mixer_selem_channel_id_t c, long v)
{ ++restores; if (restores == fail_restore) return -EIO; e->value[c] = v; return 0; }
int snd_mixer_selem_set_playback_switch(snd_mixer_elem_t *e, snd_mixer_selem_channel_id_t c, int v)
{ ++restores; if (restores == fail_restore) return -EIO; e->enabled[c] = v; return 0; }
const char *snd_strerror(int rc) { (void)rc; return "injected ALSA failure"; }

int main(void)
{
    reset();
    CHECK(audio_mixer_apply_volumes(80, 50) == AUDIO_MIXER_OK);
    CHECK(opens == 1 && closes == 1 && writes == 5);
    CHECK(elements[1].value[0] == 64 && elements[1].value[1] == 64);
    CHECK(elements[2].value[0] == 64 && elements[2].value[1] == 64);
    CHECK(elements[3].value[0] == 204 && elements[3].value[1] == 204);
    CHECK(elements[4].enabled[0] == 1 && elements[5].enabled[0] == 1);
    CHECK(memcmp(&elements[0], &original[0], sizeof(elements[0])) == 0);

    reset();
    CHECK(audio_mixer_apply_volumes(-1, 50) == AUDIO_MIXER_ERROR);
    CHECK(audio_mixer_apply_volumes(100, 101) == AUDIO_MIXER_ERROR);
    CHECK(audio_mixer_set_volume(50, NULL) == AUDIO_MIXER_ERROR);
    CHECK(audio_mixer_set_volume(50, "all") == AUDIO_MIXER_ERROR);
    CHECK(audio_mixer_get_volume("unknown") == -1 && opens == 0);

    for (int phase = 1; phase <= 4; ++phase) {
        reset(); fail_init = phase;
        CHECK(audio_mixer_apply_volumes(100, 50) == AUDIO_MIXER_ERROR);
        CHECK(writes == 0 && closes == (phase == 1 ? 0 : 1));
    }
    for (int fault = 0; fault < 6; ++fault) {
        reset();
        if (fault == 0) elements[2].name = "unrelated";
        if (fault == 1) elements[5].playback_switch = 0;
        if (fault == 2) elements[1].max = elements[1].min;
        if (fault == 3) elements[2].channel[0] = elements[2].channel[1] = 0;
        if (fault == 4) fail_read = 1;
        if (fault == 5) empty = 1;
        CHECK(audio_mixer_apply_volumes(100, 50) == AUDIO_MIXER_ERROR);
        CHECK(writes == 0 && closes == 1);
    }

    /* 五个写入位置逐一失败，所有旧音量、开关和左右差异都须完整恢复。 */
    for (int position = 1; position <= 5; ++position) {
        reset(); fail_write = position;
        CHECK(audio_mixer_apply_volumes(100, 50) == AUDIO_MIXER_ERROR);
        CHECK(memcmp(elements, original, sizeof(elements)) == 0);
        CHECK(restores == position * 2 && closes == 1);
    }
    reset(); fail_write = 5; fail_restore = 1;
    CHECK(audio_mixer_apply_volumes(100, 50) == AUDIO_MIXER_STATE_UNKNOWN);
    CHECK(restores == 10 && closes == 1);   // 恢复失败也继续尝试其它控件
    CHECK(elements[1].value[0] == original[1].value[0]);

    reset();
    CHECK(audio_mixer_apply_volumes(0, 0) == AUDIO_MIXER_OK && elements[1].value[0] == 0);
    CHECK(audio_mixer_apply_volumes(100, 100) == AUDIO_MIXER_OK && elements[1].value[0] == 127);
    reset(); elements[1].min = -50; elements[1].max = 50;
    CHECK(audio_mixer_set_volume(20, HEADPHONE) == AUDIO_MIXER_OK && elements[1].value[0] == -30);

    reset(); elements[1].channel[0] = 0; elements[1].value[1] = 102;
    CHECK(audio_mixer_get_volume(HEADPHONE) == 80);
    CHECK(writes == 0 && restores == 0 && closes == 1);
    CHECK(elements[4].enabled[0] == 0);   // 读音量不能顺带解除静音
    printf("PASS audio_mixer: %d checks; partial writes, per-channel rollback, unknown state\n", checks);
    return 0;
}
