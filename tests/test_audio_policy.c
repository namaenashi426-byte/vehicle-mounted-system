#include "test_common.h"
#include "services/audio_policy.h"

int main(void)
{
    AudioFinishContext context = { 2, 0, -1, 0, 0, 0, 0, 1, AUDIO_REPEAT_ALL };
    AudioFinishDecision decision = audio_finish_decide(&context);
    CHECK(decision.action == AUDIO_FINISH_START_TRACK && decision.next_track == 1);
    context.current_track = 1;
    decision = audio_finish_decide(&context);
    CHECK(decision.action == AUDIO_FINISH_START_TRACK && decision.next_track == 0);
    context.repeat_mode = AUDIO_REPEAT_ONE;
    CHECK(audio_finish_decide(&context).next_track == 1);
    context.repeat_mode = AUDIO_REPEAT_OFF;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_IDLE);
    context.current_track = 0;
    CHECK(audio_finish_decide(&context).next_track == 1);

    /* NormalExit + 非零码属于故障；任何循环模式都不能忙重试坏文件。 */
    context.exit_code = 1;
    for (int mode = AUDIO_REPEAT_ALL; mode <= AUDIO_REPEAT_OFF; ++mode) {
        context.repeat_mode = (AudioRepeatMode)mode;
        CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_ERROR);
    }
    context.normal_exit = 0;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_ERROR);
    context.manual_stop = 1;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_IDLE);
    context.pending_track = 1;
    decision = audio_finish_decide(&context);
    CHECK(decision.action == AUDIO_FINISH_START_TRACK && decision.next_track == 1);
    context.shutting_down = 1;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_IDLE);
    context.shutting_down = 0;
    context.process_failed = 1;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_ERROR);
    context.process_failed = 0;
    context.pending_track = 2;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_ERROR);
    context.track_count = 0;
    CHECK(audio_finish_decide(&context).action == AUDIO_FINISH_ERROR);
    CHECK(audio_finish_decide(NULL).action == AUDIO_FINISH_ERROR);
    printf("PASS audio_policy: %d checks\n", checks);
    return 0;
}
