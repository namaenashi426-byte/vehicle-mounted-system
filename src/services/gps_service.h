#ifndef GPS_SERVICE_H
#define GPS_SERVICE_H

#include <stddef.h>
#include <pthread.h>
#include "services/nmea.h"
#include "services/gps_queue.h"

#define GPS_NORMAL   0
#define GPS_EXIT     -1
#define DATA_GET     0
#define DATA_NOT_GET -1

#define BAUD_RATE B9600
#define VTIME_OUT 1 * 10  // 单位 0.1 秒，这里为 1 秒

typedef struct{
    int fd;                   // 扩展板串口文件描述符
    pthread_t thread;         // GPS 数据读取线程
    pthread_mutex_t lock;     // 保护 running 标志
    GpsQueue queue;           // 非阻塞环形队列
    int running;              // 线程继续读取的标志，持 lock 访问
    int gps_started;          // 服务已启动、需要回收，不表示已定位
}GpsService;

/* 主线程串行调用，gps 对象须存活到 stop 结束。 */

/* 启动指定串口的 GPS 服务：0 成功，-1 失败；活动实例不可重复启动。 */
int gps_service_start(GpsService *gps, const char *dev);

/* 取队头一条到 out：0 取得，-1 未取得或参数错；不等待新数据。 */
int gps_service_get(GpsService *gps, GpsFix *out);

/* 等待线程退出并释放资源，可重复调用。 */
void gps_service_stop(GpsService *gps);

#endif
