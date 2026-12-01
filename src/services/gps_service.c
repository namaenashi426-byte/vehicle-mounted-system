/* GPS 数据流：UART -> 按行拼接 -> GGA/RMC 解析与合并 -> 队列 -> 主线程。
 * RMC 只补日期/速度/航向，定位有效性和卫星/HDOP 仍以 GGA 为准。
 * read 带超时，确保无数据时也能检查退出请求。 */
#include <services/gps_service.h>
#include <services/log.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <termios.h>
#include <errno.h>
#include <time.h>

static long long monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* GPS 线程入口：arg 借用服务对象，线程返回前对象必须一直有效。 */
static void* gps_thread(void* arg)
{
    GpsService* gps = (GpsService*) arg;

    char buf[128];         // 本次 read 返回的字节，可含半句、多句或杂散字符
    int len_buf = sizeof(buf);
    char line[len_buf];    // 跨多次 read 保留的报文行，末尾预留位置放 '\0'
    int len_line = 0;      // 行缓冲累积数据长度
    int flag_satrt = 0;    // 行缓冲累积开始标志位
    GpsRmc last_rmc;       // RMC 提供日期/速度，GGA 提供质量/卫星
    memset(&last_rmc, 0, sizeof(last_rmc));
    int have_rmc = 0;
    long long last_rmc_ms = 0;
    while(1)
    {
        /* 只在复制 running 时持锁；先解锁再检查退出，避免带锁 break。 */
        pthread_mutex_lock(&gps->lock);
        int running = gps->running;       // 线程结束条件
        pthread_mutex_unlock(&gps->lock);
        if (running == 0) break;

        /*数据读取*/
        int n = read(gps->fd, buf, len_buf);

        /*读取出错*/
        if (n < 0) {
            /*打断重试*/
            if (errno == EINTR) {
                continue;
            }
            /*其余出错则结束线程*/
            pthread_mutex_lock(&gps->lock);
            gps->running = 0;
            pthread_mutex_unlock(&gps->lock);
            break;
        }

        /*读到0字节（读取超时）*/
        if (n == 0) {
            continue;
        }

        /*
         * read 的字节块不等于完整报文，逐字符拼行：
         *   $    ：开始累计；半行保留到下次 read。
         *   换行 ：结束本行，交给解析器。
         *   超长 ：丢弃本行及本次剩余字节，下次重新找 $。
         */
        for (int i = 0; i < n; i++) {
            char c = buf[i];

            /*碰到$符置标志位并开始积累*/
            if (flag_satrt == 0 && c == '$') {
                line[len_line++] = c;
                flag_satrt = 1;
            }

            /*持续积累*/
            else if (flag_satrt == 1) {

                /*未读到换行符*/
                if (c != '\n') {
                    line[len_line++] = c;
                    if (len_line >= len_buf) {    // 超长丢弃
                        len_line = 0;
                        flag_satrt = 0;
                        break;
                    }
                    continue;
                }

                /*读到换行符*/
                else if (line[len_line-1] == '\r') {    // line 去除末尾'\r'
                        len_line--;
                }
                line[len_line] = '\0';    // 当前位置截断

                /* 初筛类型后交给解析器校验；合法的无定位报文也入队，valid=0。 */
                if (strchr(line, '*') != NULL &&
                    strncmp(line + 3, "RMC", 3) == 0) {
                    GpsRmc rmc;
                    if (nmea_parse_rmc(line, &rmc) == 0) {
                        last_rmc = rmc;
                        have_rmc = 1;
                        last_rmc_ms = monotonic_ms();
                    }
                } else if (strchr(line, '*') !=NULL &&
                           strncmp(line + 3, "GGA", 3) == 0)
                {
                    GpsFix fix;
                    if (nmea_parse_gga(line, &fix) != 0) {
                        log_err("parse_gga error !", NULL);
                    }
                    else {
                        /* GGA 没有日期/速度；若同一轮已有有效 RMC，合并进去。
                         * 不改变 GGA 的定位有效性，RMC 只补日期和速度。 */
                        if (have_rmc && last_rmc.valid &&
                            monotonic_ms() - last_rmc_ms <= 3000) {
                            fix.has_date = 1;
                            fix.year = last_rmc.year;
                            fix.month = last_rmc.month;
                            fix.day = last_rmc.day;
                            fix.speed_kmh = last_rmc.speed_knots * 1.852;
                            fix.course_deg = last_rmc.course_deg;
                        }
                        /*已解析的 GPS 数据入队*/
                        int dropped = gps_queue_push(&gps->queue, &fix);
                        if (dropped == 1) {
                            log_warn("gps queue full, drop oldest", NULL);
                        }
                    }
                }
                len_line = 0;      // 积累长度清零
                flag_satrt = 0;    // 开始积累标志位清零
            }
            continue;
        }
    }

    return NULL;
}

/* 返回已配置的 fd，失败返回 GPS_EXIT；中途失败在本函数内关闭串口。 */
static int open_uart(const char* dev_file, speed_t baud)
{
    int fd = open(dev_file, O_RDWR | O_NOCTTY);    // 以读写方式打开，并禁止将其设为控制终端
    if (fd < 0) {
        perror("open");
        return GPS_EXIT;
    }

    struct termios tty;    // 终端属性结构体（含各种控制标志cf）

    /* 读取现有串口属性到 tty，后续在这个副本上修改。 */
    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        close(fd);
        return GPS_EXIT;
    }

    /*配置串口终端为原始模式*/
    cfmakeraw(&tty);    // 串口收到的数据将尽量原样交给程序，适合GPS这种文本/二进制流

    /* CLOCAL 表示不等待调制解调器控制线，CREAD 允许接收数据。 */
    tty.c_cflag |= (CLOCAL | CREAD);

    /*配置串口终端使用 8N1 数据格式：8 数据位、无校验、1 停止位*/
    tty.c_cflag &= ~CSIZE;      // 清数据位
    tty.c_cflag |= CS8;         // 设8数据位
    tty.c_cflag &= ~PARENB;     // 不使用奇偶校验
    tty.c_cflag &= ~CSTOPB;     // 清2停止位标志，即使用1停止位
    tty.c_cflag &= ~CRTSCTS;    // 关闭硬件流控

    /* VMIN=0、VTIME=10：无数据时 read 约 1 秒超时，随后可检查 running。 */
    tty.c_cc[VMIN] = 0;             // 允许读到 0 字节就返回
    tty.c_cc[VTIME] = VTIME_OUT;    // 设置读取超时为 1s

    /*配置串口终端波特率*/
    if (cfsetspeed(&tty, baud) != 0) {
        perror("cfsetspeed");
        close(fd);
        return GPS_EXIT;
    }

    /* 把修改后的 tty 应用到串口，TCSANOW 表示立即生效。 */
    if (tcsetattr(fd, TCSANOW, &tty) != 0) {    // TCSANOW 立即生效
        perror("tcsetattr");
        close(fd);
        return GPS_EXIT;
    }

    return fd;
}

/* 启动顺序：串口 -> 队列 -> 状态锁 -> 线程；失败时回收此前已取得的资源。 */
int gps_service_start(GpsService *gps, const char *dev)
{
    if (gps == NULL || dev == NULL) return GPS_EXIT;

    gps->running = 0;
    gps->gps_started = 0;
    gps->fd = -1;                 // -1 表示当前不拥有串口，便于审查失败路径

    /*串口启动*/
    gps->fd = open_uart(dev, BAUD_RATE);
    if (gps->fd < 0) {
        log_err("open_uart fail !", NULL);
        return GPS_EXIT;
    }

    /*初始化环形队列*/
    if (gps_queue_init(&gps->queue) != 0) {
        close(gps->fd);
        gps->fd = -1;
        return GPS_EXIT;
    }

    /*创建 GPS 线程互斥锁*/
    if (pthread_mutex_init(&gps->lock, NULL) != 0) {
        gps_queue_destroy(&gps->queue);
        close(gps->fd);
        gps->fd = -1;
        return GPS_EXIT;
    }

    gps->running = 1;            // GPS 启动
    gps->gps_started = 1;        // GPS 服务开启

    /*创建 GPS 线程*/
    int rc = pthread_create(&gps->thread, NULL, gps_thread, gps);
    if (rc != 0) {
        log_err("gps_thread create fail !", NULL);
        gps->running = 0;        // GPS 关闭
        gps->gps_started = 0;    // GPS 服务关闭
        close(gps->fd);
        gps_queue_destroy(&gps->queue);
        pthread_mutex_destroy(&gps->lock);
        gps->fd = -1;
        return GPS_EXIT;
    }

    return GPS_NORMAL;
}

/* 按入队顺序取一条；当前接口用 -1 同时表示队列空和参数错误。 */
int gps_service_get(GpsService *gps, GpsFix *out)
{
    if (gps == NULL || out == NULL || !gps->gps_started) return GPS_EXIT;

    /*拿取 GPS 数据并出队*/
    if (gps_queue_pop(&gps->queue, out) == 1) return DATA_GET;
    else return DATA_NOT_GET;
}

/*结束 GPS 线程*/
void gps_service_stop(GpsService *gps)
{
    if (gps == NULL || !gps->gps_started) return;

    /*改 GPS 运行状态*/
    pthread_mutex_lock(&gps->lock);
    gps->running = 0;
    pthread_mutex_unlock(&gps->lock);

    /* 先 join，再销毁锁/队列和关闭 fd，避免线程仍在使用这些资源。 */
    pthread_join(gps->thread, NULL);
    pthread_mutex_destroy(&gps->lock);

    /*服务关闭*/
    gps->gps_started = 0;

    /*队列销毁*/
    gps_queue_destroy(&gps->queue);

    /*释放文件描述符*/
    close(gps->fd);
    gps->fd = -1;
}
