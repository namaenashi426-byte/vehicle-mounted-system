/* aplay 结束策略：应用退出 -> 故障 -> 主动切歌/停止 -> 自然结束的循环模式。 */
#include "services/audio_policy.h"
#include <stddef.h>

AudioFinishDecision audio_finish_decide(const AudioFinishContext *context)
{
    AudioFinishDecision result = { AUDIO_FINISH_IDLE, -1 };
    if (context == NULL) {
        result.action = AUDIO_FINISH_ERROR;
        return result;
    }
    /* 程序关闭优先于待切曲目和循环模式，否则清理旧 aplay 反而可能启动新 aplay。 */
    if (context->shutting_down) return result;
    if (context->process_failed || context->track_count <= 0 ||
        context->current_track < 0 || context->current_track >= context->track_count) {
        result.action = AUDIO_FINISH_ERROR;
        return result;
    }
    /* 主动终止旧进程不算播放故障，UI 已排除这类 Crashed。
     * 有 pending_track 就切歌，只有 manual_stop 就停止。 */
    if (context->pending_track >= 0) {
        if (context->pending_track >= context->track_count) {
            result.action = AUDIO_FINISH_ERROR;
        } else {
            result.action = AUDIO_FINISH_START_TRACK;
            result.next_track = context->pending_track;
        }
        return result;
    }
    if (context->manual_stop) return result;
    /* NormalExit 不代表业务成功：aplay 也会用非零退出码报告文件/声卡错误。
     * 故障停止在 Error，等待用户重试，避免 RepeatAll/One 无限重启坏文件。 */
    if (!context->normal_exit || context->exit_code != 0) {
        result.action = AUDIO_FINISH_ERROR;
        return result;
    }
    /* 只有正常播放完毕才执行循环策略：One 重播本曲，All 末曲回到首曲，
     * Off 仍顺序播放后续曲目，但到列表末尾就停止，不绕回。 */
    if (context->repeat_mode == AUDIO_REPEAT_ONE) {
        result.action = AUDIO_FINISH_START_TRACK;
        result.next_track = context->current_track;
    } else if (context->repeat_mode == AUDIO_REPEAT_ALL ||
               (context->repeat_mode == AUDIO_REPEAT_OFF &&
                context->current_track + 1 < context->track_count)) {
        result.action = AUDIO_FINISH_START_TRACK;
        result.next_track = (context->current_track + 1) % context->track_count;
    }
    return result;
}
