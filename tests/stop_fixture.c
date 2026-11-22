#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* 只用于停止脚本集成验证：READY 后等待信号，用标记文件证明正常清理确实运行。 */
static volatile sig_atomic_t stopping = 0;
static void stop_request(int signal_number) { (void)signal_number; stopping = 1; }

int main(int argc, char **argv)
{
    const int ignore = argc > 1 && strcmp(argv[1], "ignore") == 0;
    signal(SIGTERM, ignore ? SIG_IGN : stop_request);
    puts("READY");
    fflush(stdout);
    while (!stopping) usleep(10000);  // 短轮询避免测试替身在检查与 pause 之间漏信号
    usleep(300000);                   // 模拟正常资源回收，脚本须等待而非立即删锁
    if (argc > 2) {
        FILE *fp = fopen(argv[2], "w");
        if (fp == NULL) return 1;
        fputs("cleaned\n", fp);
        fclose(fp);
    }
    return 0;
}
