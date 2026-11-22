#ifndef GPS_QUEUE_H
#define GPS_QUEUE_H

#include <stddef.h>
#include <pthread.h>
#include "services/nmea.h"

#define QUEUE_CAPACITY 16

typedef struct{
    GpsFix queue[QUEUE_CAPACITY];
    size_t head;             // 下一条待读数据的下标
    size_t tail;             // 下一条新数据的写入下标
    size_t count;            // 有效条数，用于区分空与满

    pthread_mutex_t lock;

    unsigned int dropped;    // 满队列时累计丢弃的旧数据条数
}GpsQueue;

/* 初始化：0 成功，-1 失败；成功后才能使用队列。 */
int gps_queue_init(GpsQueue *q);

/* 销毁前须停止所有使用队列的线程。 */
void gps_queue_destroy(GpsQueue *q);

/* 复制入队：0 正常，1 丢弃了最旧项，-1 参数错。 */
int gps_queue_push(GpsQueue *q, const GpsFix *fix);

/* 复制队头到 out：1 取得，0 队列空，-1 参数错；空时不改 out。 */
int gps_queue_pop(GpsQueue *q, GpsFix *out);

#endif
