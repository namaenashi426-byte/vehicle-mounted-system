/* GPS 线程入队，主线程按刷新周期出队；保存 GpsFix 副本，满时丢最旧项。
 * 不等待数据/空间，但获取互斥锁仍可能短暂等待。 */
#include "services/gps_queue.h"
#include <string.h>

int gps_queue_init(GpsQueue* q)
{
    /*空指针返回*/
    if(q == NULL) return -1;

    /*初始化普通变量*/
    memset(q->queue, 0, sizeof(q->queue));
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    q->dropped = 0;

    /* 锁同时保护下标、条数和数组。 */
    if(pthread_mutex_init(&q->lock, NULL) != 0){
        return -1;
    }
    return 0;
}

void gps_queue_destroy(GpsQueue* q)
{
    if (q == NULL) return;

    pthread_mutex_destroy(&q->lock);
}

/* 下标用 % 回绕；head 是下一读位置，tail 是下一写位置。 */
int gps_queue_push(GpsQueue* q, const GpsFix *fix)
{
    if (q == NULL || fix == NULL) return -1;

    pthread_mutex_lock(&q->lock);

    int dropped = 0;    // 指示是否丢弃数据

    /* 满时先跳过最旧项，再照常写入；q->dropped 累计丢弃数，dropped 只记本次。 */
    if (q->count == QUEUE_CAPACITY) {
        q->head = (q->head + 1) % QUEUE_CAPACITY;    // 头部箭头移向下一位
        q->count--;
        q->dropped++;
        dropped = 1;
    }

    /*在队列尾部写数据*/
    q->queue[q->tail] = *fix;
    q->tail = (q->tail + 1) % QUEUE_CAPACITY;
    q->count++;

    pthread_mutex_unlock(&q->lock);
    return dropped;
}

/* 按入队顺序取队头，不跳过积压直接取最新项。 */
int gps_queue_pop(GpsQueue *q, GpsFix *out)
{
    if (q == NULL || out == NULL) return -1;

    pthread_mutex_lock(&q->lock);

    /*队列空时取不到数据，返回 0*/
    if (q->count == 0) {
        pthread_mutex_unlock(&q->lock);
        return 0;
    }

    /*在队列头部取数据*/
    *out = q->queue[q->head];
    q->head = (q->head + 1) % QUEUE_CAPACITY;
    q->count--;

    pthread_mutex_unlock(&q->lock);
    return 1;
}
