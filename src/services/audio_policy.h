#ifndef AUDIO_POLICY_H
#define AUDIO_POLICY_H

/* 根据进程结果和用户操作决定播放结束后的动作。 */
typedef enum {
    AUDIO_REPEAT_ALL,
    AUDIO_REPEAT_ONE,
    AUDIO_REPEAT_OFF
} AudioRepeatMode;

typedef enum {
    AUDIO_FINISH_IDLE,
    AUDIO_FINISH_ERROR,
    AUDIO_FINISH_START_TRACK
} AudioFinishAction;

typedef struct {
    int track_count;
    int current_track;
    int pending_track;       // -1 表示没有等待切换的曲目
    int manual_stop;         // 用户主动停止或切歌
    int shutting_down;       // 应用正在退出，禁止续播
    int process_failed;      // errorOccurred 已确认的非主动错误
    int exit_code;           // 0 成功，非零表示 aplay 报错
    int normal_exit;         // 非信号终止，仍须检查 exit_code
    AudioRepeatMode repeat_mode;
} AudioFinishContext;

typedef struct {
    AudioFinishAction action;
    int next_track;          // 只有 START_TRACK 时有效，其余为 -1
} AudioFinishDecision;

/* 返回下一步动作和目标曲目，不修改 context；NULL 返回 ERROR。 */
AudioFinishDecision audio_finish_decide(const AudioFinishContext *context);

#endif
