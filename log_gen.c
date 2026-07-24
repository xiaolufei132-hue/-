/*
 * log_gen.c — 日志生成器 (Linux版)
 * 每秒往目标文件追加一行随机日志
 * 用法: ./log_gen <文件名>
 * 示例: ./log_gen logs_A.txt
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *LEVELS[] = {"INFO", "INFO", "INFO", "WARN", "ERROR"};
static const int NUM_LEVELS = 5;

static const char *ACTIONS[] = {
    "用户登录成功", "用户登出", "查询余额",
    "转账 100 元", "转账 500 元", "转账 1000 元",
    "订单创建成功 #%04d", "订单支付完成 #%04d",
    "数据库查询耗时 %dms", "缓存命中",
    "接口调用 /api/user", "接口调用 /api/order",
    "系统心跳检测", "配置加载完成",
    "连接池获取连接", "连接池释放连接",
    "CPU 使用率 %d%%", "内存使用率 %d%%",
    "磁盘写入 %dKB", "收到外部通知"
};
static const int NUM_ACTIONS = 20;
static int g_order_id = 0;

int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr, "用法: %s <文件名>\n", argv[0]);
        fprintf(stderr, "示例: %s logs_A.txt\n", argv[0]);
        return 1;
    }

    const char *path = argv[1];
    printf("=== 日志生成器 ===\n");
    printf("目标文件: %s\n", path);
    printf("每 1 秒追加一行，Ctrl+C 退出\n\n");

    srand((unsigned)time(NULL));

    while (1) {
        FILE *f = fopen(path, "a");
        if (!f) {
            perror("打开文件失败");
            return 1;
        }

        const char *level = LEVELS[rand() % NUM_LEVELS];
        const char *fmt = ACTIONS[rand() % NUM_ACTIONS];
        char msg[256];

        if (strstr(fmt, "%d"))
            snprintf(msg, sizeof(msg), fmt, rand() % 100);
        else if (strstr(fmt, "%04d"))
            snprintf(msg, sizeof(msg), fmt, ++g_order_id);
        else
            strncpy(msg, fmt, sizeof(msg) - 1);

        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        fprintf(f, "[%s] [%02d:%02d:%02d] %s\n",
                level, tm->tm_hour, tm->tm_min, tm->tm_sec, msg);
        fclose(f);

        printf("  [%02d:%02d:%02d] %s %s\n",
               tm->tm_hour, tm->tm_min, tm->tm_sec, level, msg);

        sleep(1);
    }

    return 0;
}
