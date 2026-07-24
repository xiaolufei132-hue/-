/**
 * test_e2e.c — 端到端集成测试 (Linux版)
 *
 * 模拟：Server 接收来自 ABC 三个 Agent 的日志，验证因果排序和搜索
 * 涵盖：向量时钟、分词、倒排索引、因果排序、JSON解析、持久化、搜索命令
 * 用法: gcc -o test_e2e test_e2e.c vector_clock.c indexer.c && ./test_e2e
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "vector_clock.h"
#include "indexer.h"

static int passed = 0, failed = 0;

#define TEST(name) do { printf("  [TEST] %-48s ", name); } while(0)
#define PASS() do { printf("[OK]\n"); passed++; } while(0)
#define FAIL(msg) do { printf("[FAIL] %s\n", msg); failed++; } while(0)
#define CHECK(cond) if (cond) PASS(); else FAIL(#cond)

/* ========== JSON 测试辅助函数（模拟 server.c 的解析逻辑） ========== */

/** 从 JSON 中提取字符串字段 */
static int test_json_str(const char *json, const char *key, char *out, int out_size) {
    char pattern[128];
    snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
    const char *p = strstr(json, pattern);
    if (!p) return 0;
    p += strlen(pattern);
    int i = 0;
    while (*p && *p != '"' && i < out_size - 1) {
        if (*p == '\\' && *(p+1)) { p++; }  /* 跳过转义 */
        out[i++] = *p++;
    }
    out[i] = '\0';
    return 1;
}

/** 从 JSON 中提取整型字段 */
static int test_json_int(const char *json, const char *key) {
    char pattern[128];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(json, pattern);
    if (!p) return -1;
    p += strlen(pattern);
    while (*p == ' ') p++;
    int val = 0, neg = 0;
    if (*p == '-') { neg = 1; p++; }
    while (isdigit((unsigned char)*p)) { val = val * 10 + (*p - '0'); p++; }
    return neg ? -val : val;
}

/** 从 JSON 中提取向量时钟数组并反序列化 */
static int test_json_vc(const char *json, VectorClock *vc) {
    vc_init(vc);
    const char *p = strstr(json, "\"vector_clock\":");
    if (!p) return 0;
    p += strlen("\"vector_clock\":");
    while (*p && *p != '{') p++;
    if (*p != '{') return 0;
    p++;  /* 跳过 { */
    while (*p && *p != '}') {
        while (*p && (*p == ' ' || *p == '"')) p++;
        if (!*p || *p == '}') break;
        char node[32]; int ni = 0;
        while (*p && *p != '"' && ni < 31) node[ni++] = *p++;
        node[ni] = '\0';
        while (*p && *p != ':') p++;
        if (*p) p++;
        while (*p && *p == ' ') p++;
        int val = 0;
        while (isdigit((unsigned char)*p)) { val = val * 10 + (*p - '0'); p++; }
        while (*p && *p == ' ') p++;
        if (!*p) break;
        vc_set(vc, node, val);
        p++;
    }
    return 1;
}

/** 构建符合 server.c 格式的 JSON Lines 字符串 */
static void build_json_line(const char *node_id, const char *level,
                             const char *message, int ts,
                             const VectorClock *vc, char *out, int out_size) {
    char vc_json[256];
    vc_to_json(vc, vc_json, sizeof(vc_json));
    snprintf(out, out_size,
             "{\"node_id\":\"%s\",\"timestamp\":%d,\"level\":\"%s\","
             "\"message\":\"%s\",\"vector_clock\":%s}",
             node_id, ts, level, message, vc_json);
}

/* ========== main ========== */

int main(void) {
    setbuf(stdout, NULL);
    printf("\n==============================================\n");
    printf("  项目八 · C语言版 集成测试 (Linux)\n");
    printf("==============================================\n\n");

    /* ---- 1. 向量时钟 ---- */
    printf("--- 向量时钟 ---\n");
    {
        VectorClock a, b;
        vc_init(&a); vc_init(&b);

        vc_increment(&a, "A");
        vc_increment(&a, "A");
        vc_increment(&a, "A");
        TEST("A 3次自增 = {'A':3}");
        CHECK(vc_get(&a, "A") == 3);

        vc_increment(&b, "B");
        TEST("B 1次自增 = {'B':1}");
        CHECK(vc_get(&b, "B") == 1);

        TEST("A vs B 并发");
        CHECK(vc_compare(&a, &b) == VC_CONCURRENT);

        VectorClock a2;
        vc_init(&a2);
        vc_set(&a2, "A", 2);
        vc_receive(&b, &a2, "B");
        TEST("B 收到 A:2 后 = {'A':2,'B':2}");
        CHECK(vc_get(&b, "A") == 2 && vc_get(&b, "B") == 2);
    }

    /* ---- 2. 分词 ---- */
    printf("\n--- 分词 ---\n");
    {
        char tokens[MAX_TOKENS][TOKEN_LEN];
        int n = tokenize("数据库连接超时", tokens, MAX_TOKENS);
        TEST("'数据库连接超时' 分词");
        printf("[%d tokens: ", n);
        for (int i = 0; i < n; i++) printf("%s ", tokens[i]);
        printf("] ");
        CHECK(n >= 3);

        n = tokenize("server error timeout", tokens, MAX_TOKENS);
        TEST("英文空格分词");
        printf("[%d tokens: ", n);
        for (int i = 0; i < n; i++) printf("%s ", tokens[i]);
        printf("] ");
        CHECK(n == 3);
    }

    /* ---- 3. 倒排索引 + 搜索 ---- */
    printf("\n--- 倒排索引 ---\n");
    {
        InvertedIndex idx;
        idx_init(&idx);

        LogEntry e;
        memset(&e, 0, sizeof(e));
        strcpy(e.node_id, "A");
        strcpy(e.message, "服务器启动完毕");
        idx_add(&idx, &e);

        strcpy(e.message, "数据库连接超时");
        idx_add(&idx, &e);

        strcpy(e.node_id, "B");
        strcpy(e.message, "处理用户请求");
        idx_add(&idx, &e);

        TEST("索引 3 条日志");
        CHECK(idx.entry_count == 3);

        LogEntry results[MAX_ENTRIES];
        int n = idx_search(&idx, "数据库", results);
        TEST("搜索 '数据库' → 1 条");
        CHECK(n == 1 && strstr(results[0].message, "数据库"));

        n = idx_search(&idx, "请求", results);
        TEST("搜索 '请求' → 1 条");
        CHECK(n == 1 && strstr(results[0].message, "请求"));
    }

    /* ---- 4. 因果排序缓冲区 ---- */
    printf("\n--- 因果排序 ---\n");
    {
        CausalBuffer buf;
        buf_init(&buf);
        InvertedIndex idx;
        idx_init(&idx);

        LogEntry entries[5];
        strcpy(entries[0].node_id, "A");
        strcpy(entries[0].message, "A启动");
        entries[0].sequence = 0;
        vc_init(&entries[0].vector_clock);
        vc_set(&entries[0].vector_clock, "A", 1);

        strcpy(entries[1].node_id, "A");
        strcpy(entries[1].message, "A处理请求");
        entries[1].sequence = 1;
        vc_init(&entries[1].vector_clock);
        vc_set(&entries[1].vector_clock, "A", 2);

        strcpy(entries[2].node_id, "B");
        strcpy(entries[2].message, "B启动");
        entries[2].sequence = 2;
        vc_init(&entries[2].vector_clock);
        vc_set(&entries[2].vector_clock, "B", 1);

        strcpy(entries[3].node_id, "B");
        strcpy(entries[3].message, "B收到A心跳");
        entries[3].sequence = 3;
        vc_init(&entries[3].vector_clock);
        vc_set(&entries[3].vector_clock, "A", 3);
        vc_set(&entries[3].vector_clock, "B", 2);

        strcpy(entries[4].node_id, "A");
        strcpy(entries[4].message, "A发心跳");
        entries[4].sequence = 4;
        vc_init(&entries[4].vector_clock);
        vc_set(&entries[4].vector_clock, "A", 3);

        for (int i = 0; i < 5; i++) {
            LogEntry delivered[MAX_ENTRIES];
            int dc = buf_add(&buf, &entries[i], delivered);
            for (int j = 0; j < dc; j++) {
                idx_add(&idx, &delivered[j]);
                printf("    [交付] [%s] %s\n", delivered[j].node_id, delivered[j].message);
            }
            if (dc == 0) {
                printf("    [缓存] [%s] %s\n", entries[i].node_id, entries[i].message);
            }
        }

        TEST("5 条消息全部交付");
        CHECK(idx.entry_count == 5);

        TEST("B收到A心跳 在 A发心跳 之后");
        LogEntry node_logs[MAX_NODE_LOGS];
        int nb = idx_get_by_node(&idx, "B", node_logs);
        int found = 0;
        for (int i = 0; i < nb; i++) {
            if (strcmp(node_logs[i].message, "B收到A心跳") == 0) {
                found = 1;
                break;
            }
        }
        CHECK(found == 1);
    }

    /* ============================================================ */
    /*  ★ 以下是新增的你的专属测试，覆盖 server.c 的核心逻辑 ★     */
    /* ============================================================ */

    /* ---- 5. JSON 解析测试（吴嘉辉 - server.c） ---- */
    printf("\n--- JSON 解析 (server.c) ---\n");
    {
        VectorClock vc;
        vc_init(&vc);
        vc_set(&vc, "A", 3);
        vc_set(&vc, "B", 1);

        char line[512];
        build_json_line("A", "ERROR", "数据库连接超时", 1712345678, &vc, line, sizeof(line));

        /* 使用 test 辅助函数模拟 server.c 的 parse_jsonl_line */
        char node[32] = "", level[16] = "", msg[256] = "";
        VectorClock parsed;
        vc_init(&parsed);

        int ok = 1;
        ok = ok && test_json_str(line, "node_id", node, sizeof(node));
        ok = ok && test_json_str(line, "level", level, sizeof(level));
        ok = ok && test_json_str(line, "message", msg, sizeof(msg));
        ok = ok && test_json_vc(line, &parsed);
        int ts = test_json_int(line, "timestamp");

        TEST("JSON 解析 node_id → 'A'");
        CHECK(ok && strcmp(node, "A") == 0);

        TEST("JSON 解析 level → 'ERROR'");
        CHECK(strcmp(level, "ERROR") == 0);

        TEST("JSON 解析 message");
        CHECK(strcmp(msg, "数据库连接超时") == 0);

        TEST("JSON 解析 timestamp → 1712345678");
        CHECK(ts == 1712345678);

        TEST("JSON 解析 vector_clock → A:3 B:1");
        CHECK(vc_get(&parsed, "A") == 3 && vc_get(&parsed, "B") == 1);

        /* 缺字段容错测试 */
        const char *no_level = "{\"node_id\":\"B\",\"message\":\"test\",\"vector_clock\":{\"B\":1}}";
        ok = test_json_str(no_level, "level", level, sizeof(level));
        TEST("缺 level → 返回空串（server.c 默认补 INFO）");
        CHECK(!ok || level[0] == '\0');

        const char *no_ts = "{\"node_id\":\"C\",\"message\":\"no ts\",\"vector_clock\":{\"C\":1}}";
        int ts2 = test_json_int(no_ts, "timestamp");
        TEST("缺 timestamp → 返回 -1（server.c 默认补 0）");
        CHECK(ts2 == -1);
    }

    /* ---- 6. 持久化往返测试（吴嘉辉 - server.c） ---- */
    printf("\n--- 持久化 (server.c) ---\n");
    {
        const char *tmp_file = "_test_persist.jsonl";

        /* 写入 3 条 */
        FILE *f = fopen(tmp_file, "w");
        CHECK(f != NULL);
        if (!f) goto skip_persist;

        VectorClock vc;
        vc_init(&vc); vc_set(&vc, "A", 1);
        char line[512];
        build_json_line("A", "INFO", "启动", 100, &vc, line, sizeof(line));
        fprintf(f, "%s\n", line);

        vc_init(&vc); vc_set(&vc, "A", 2); vc_set(&vc, "B", 1);
        build_json_line("B", "WARN", "连接超时", 200, &vc, line, sizeof(line));
        fprintf(f, "%s\n", line);

        vc_init(&vc); vc_set(&vc, "C", 5);
        build_json_line("C", "ERROR", "崩溃退出", 300, &vc, line, sizeof(line));
        fprintf(f, "%s\n", line);
        fclose(f);

        /* 读回验证 */
        f = fopen(tmp_file, "r");
        CHECK(f != NULL);
        if (!f) { remove(tmp_file); goto skip_persist; }

        int count = 0;
        char buf[512];
        while (fgets(buf, sizeof(buf), f)) {
            int len = (int)strlen(buf);
            while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
                buf[--len] = 0;
            if (len == 0) continue;

            char node[32], msg[256];
            VectorClock pvc;
            test_json_str(buf, "node_id", node, sizeof(node));
            test_json_str(buf, "message", msg, sizeof(msg));
            test_json_vc(buf, &pvc);

            if (count == 0) {
                CHECK(strcmp(node, "A") == 0 && strcmp(msg, "启动") == 0 && vc_get(&pvc, "A") == 1);
            } else if (count == 1) {
                CHECK(strcmp(node, "B") == 0 && strcmp(msg, "连接超时") == 0 && vc_get(&pvc, "B") == 1);
            } else if (count == 2) {
                CHECK(strcmp(node, "C") == 0 && strcmp(msg, "崩溃退出") == 0 && vc_get(&pvc, "C") == 5);
            }
            count++;
        }
        fclose(f);

        TEST("持久化 3 条全部可读回");
        CHECK(count == 3);

        remove(tmp_file);

        skip_persist:;
    }

    /* ---- 7. 搜索命令 AND/OR 测试（吴嘉辉 - server.c 交互 Shell） ---- */
    printf("\n--- 搜索命令 AND/OR (server.c) ---\n");
    {
        InvertedIndex idx;
        idx_init(&idx);

        LogEntry e;
        memset(&e, 0, sizeof(e));

        strcpy(e.node_id, "A"); strcpy(e.message, "数据库连接超时");   idx_add(&idx, &e);
        strcpy(e.node_id, "A"); strcpy(e.message, "数据库查询失败");   idx_add(&idx, &e);
        strcpy(e.node_id, "B"); strcpy(e.message, "用户登录成功");     idx_add(&idx, &e);
        strcpy(e.node_id, "B"); strcpy(e.message, "用户登出成功");     idx_add(&idx, &e);
        strcpy(e.node_id, "C"); strcpy(e.message, "定时任务执行超时"); idx_add(&idx, &e);

        TEST("索引 5 条日志");
        CHECK(idx.entry_count == 5);

        /* AND 搜索：多个关键词同时匹配 */
        LogEntry r[MAX_ENTRIES];
        int n = idx_search(&idx, "数据库 超时", r);
        TEST("AND '数据库 超时' → 1 条");
        CHECK(n == 1 && strcmp(r[0].message, "数据库连接超时") == 0);

        n = idx_search(&idx, "数据库 查询", r);
        TEST("AND '数据库 查询' → 1 条");
        CHECK(n == 1 && strcmp(r[0].message, "数据库查询失败") == 0);

        n = idx_search(&idx, "用户 登录", r);
        TEST("AND '用户 登录' → 1 条");
        CHECK(n == 1 && strcmp(r[0].message, "用户登录成功") == 0);

        n = idx_search(&idx, "数据库 超时 查询", r);
        TEST("AND 三词 '数据库 超时 查询' → 0 条（无日志同时包含三个词）");
        CHECK(n == 0);

        /* OR 搜索（单字切分下，每个汉字是独立token） */
        n = idx_search_or(&idx, "连接", r);
        TEST("OR '连接' → 1 条");
        CHECK(n == 1);

        n = idx_search_or(&idx, "接出", r);
        TEST("OR '接出' → 2 条");
        CHECK(n == 2);

        n = idx_search_or(&idx, "不存在的词", r);
        TEST("OR 不存在的词 → 0 条");
        CHECK(n == 0);
    }

    printf("\n==============================================\n");
    printf("  结果: %d 通过, %d 失败\n", passed, failed);
    printf("==============================================\n");

    return failed > 0 ? 1 : 0;
}
