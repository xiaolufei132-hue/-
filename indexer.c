/*
 * indexer.c — 倒排索引 + 分词 + 因果缓冲区实现
 */
#include "indexer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ============ 分词 ============ */
int tokenize(const char *text, char tokens[][TOKEN_LEN], int max_tokens) {
    int count = 0;
    const char *p = text;

    while (*p && count < max_tokens) {
        /* 跳过空白和标点 */
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'
               || *p == ',' || *p == '.' || *p == '!' || *p == '?') p++;
        if (!*p) break;

        /* 英文字母 → 连续收集 */
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) {
            int ti = 0;
            while (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')
                    || (*p >= '0' && *p <= '9')) && ti < TOKEN_LEN - 1) {
                tokens[count][ti++] = *p++;
            }
            tokens[count][ti] = '\0';
            count++;
        }
        /* 中文字符 → 单字切分 (简洁方案，确保召回率) */
        else if ((unsigned char)*p >= 0x80) {
            int len = 3;
            if (((unsigned char)p[0] & 0xE0) == 0xE0) len = 3;
            else if (((unsigned char)p[0] & 0xC0) == 0xC0) len = 2;
            else len = 1;
            if (len < TOKEN_LEN && count < max_tokens) {
                memcpy(tokens[count], p, len);
                tokens[count][len] = '\0';
                count++;
            }
            p += len;
        }
        /* 数字 */
        else if (*p >= '0' && *p <= '9') {
            int ti = 0;
            while (*p >= '0' && *p <= '9' && ti < TOKEN_LEN - 1)
                tokens[count][ti++] = *p++;
            tokens[count][ti] = '\0';
            count++;
        } else {
            p++;
        }
    }
    return count;
}

/* ============ 哈希倒排索引 ============ */

/* djb2 哈希函数 */
static unsigned long hash_str(const char *str) {
    unsigned long h = 5381;
    int c;
    while ((c = (unsigned char)*str++))
        h = ((h << 5) + h) + c;
    return h;
}

/* 查找 token 对应的桶（只读），返回桶下标或 -1 */
static int hash_find(const InvertedIndex *idx, const char *token) {
    unsigned long h = hash_str(token) % INDEX_BUCKETS;
    int start = (int)h;
    do {
        if (idx->hash_counts[h] == 0) return -1;
        if (strcmp(idx->hash_tokens[h], token) == 0) return h;
        h = (h + 1) % INDEX_BUCKETS;
    } while ((int)h != start);
    return -1;
}

/* 查找或创建 token 桶，返回桶下标或 -1（表满） */
static int hash_find_or_create(InvertedIndex *idx, const char *token) {
    /* 先尝试查找已有 */
    int f = hash_find(idx, token);
    if (f >= 0) return f;

    /* 未找到，找空位插入 */
    unsigned long h = hash_str(token) % INDEX_BUCKETS;
    int start = (int)h;
    do {
        if (idx->hash_counts[h] == 0) {
            strncpy(idx->hash_tokens[h], token, TOKEN_LEN - 1);
            idx->hash_tokens[h][TOKEN_LEN - 1] = '\0';
            return h;
        }
        h = (h + 1) % INDEX_BUCKETS;
    } while ((int)h != start);
    return -1;
}

/* ============ 旧索引（节点索引） ============ */
static int idx_find_node(InvertedIndex *idx, const char *node_id) {
    for (int i = 0; i < idx->node_index_node_count; i++) {
        if (strcmp(idx->node_index_ids[i], node_id) == 0)
            return i;
    }
    return -1;
}

static int idx_add_node(InvertedIndex *idx, const char *node_id) {
    if (idx->node_index_node_count >= VC_MAX_NODES) return -1;
    int i = idx->node_index_node_count++;
    strncpy(idx->node_index_ids[i], node_id, VC_NODE_ID_LEN - 1);
    idx->node_index_ids[i][VC_NODE_ID_LEN - 1] = '\0';
    idx->node_index_offsets[i] = idx->entry_count;
    idx->node_index_counts[i] = 0;
    return i;
}

void idx_init(InvertedIndex *idx) {
    memset(idx, 0, sizeof(*idx));
}

/* 检查 entry 下标 ei 是否在 token 桶内 */
static bool idx_in_bucket(const InvertedIndex *idx, int bucket, int ei) {
    for (int i = 0; i < idx->hash_counts[bucket]; i++)
        if (idx->hash_lists[bucket][i] == ei) return true;
    return false;
}

void idx_add(InvertedIndex *idx, const LogEntry *entry) {
    if (idx->entry_count >= MAX_ENTRIES) return;
    int ei = idx->entry_count;
    idx->entries[ei] = *entry;

    /* 分词后挂到哈希桶 */
    char tokens[MAX_TOKENS][TOKEN_LEN];
    int tcount = tokenize(entry->message, tokens, MAX_TOKENS);
    for (int i = 0; i < tcount; i++) {
        int bucket = hash_find_or_create(idx, tokens[i]);
        if (bucket >= 0 && idx->hash_counts[bucket] < MAX_ENTRIES)
            idx->hash_lists[bucket][idx->hash_counts[bucket]++] = ei;
    }

    /* 更新节点索引 */
    int ni = idx_find_node(idx, entry->node_id);
    if (ni < 0) ni = idx_add_node(idx, entry->node_id);
    if (ni >= 0) idx->node_index_counts[ni]++;

    idx->entry_count++;
}

int idx_search(const InvertedIndex *idx, const char *query,
               LogEntry results[]) {
    char q_tokens[MAX_TOKENS][TOKEN_LEN];
    int q_count = tokenize(query, q_tokens, MAX_TOKENS);
    if (q_count == 0) return 0;

    /* 从第一个 token 的哈希桶获取候选集 */
    int candidates[MAX_ENTRIES];
    int ccount = 0;
    {
        int bucket = hash_find(idx, q_tokens[0]);
        if (bucket >= 0) {
            for (int i = 0; i < idx->hash_counts[bucket]; i++)
                candidates[ccount++] = idx->hash_lists[bucket][i];
        }
    }
    if (ccount == 0) return 0;

    /* 单 token 查询，直接返回 */
    if (q_count == 1) {
        for (int i = 0; i < ccount; i++)
            results[i] = idx->entries[candidates[i]];
        return ccount;
    }

    /* 多 token AND 过滤：候选条目必须包含所有 query token */
    int res_count = 0;
    for (int ci = 0; ci < ccount && res_count < MAX_ENTRIES; ci++) {
        int ei = candidates[ci];
        char msg_tokens[MAX_TOKENS][TOKEN_LEN];
        int m_count = tokenize(idx->entries[ei].message, msg_tokens, MAX_TOKENS);

        bool all_found = true;
        for (int qi = 1; qi < q_count; qi++) {
            bool found = false;
            for (int mi = 0; mi < m_count; mi++) {
                if (strcmp(q_tokens[qi], msg_tokens[mi]) == 0) {
                    found = true; break;
                }
            }
            if (!found) { all_found = false; break; }
        }

        if (all_found)
            results[res_count++] = idx->entries[ei];
    }
    return res_count;
}

int idx_get_by_node(const InvertedIndex *idx, const char *node_id,
                    LogEntry results[]) {
    int ni = idx_find_node((InvertedIndex *)idx, node_id);
    if (ni < 0) return 0;

    /* 简单扫描全部条目（节点索引只记了计数） */
    int count = 0;
    for (int ei = 0; ei < idx->entry_count && count < MAX_NODE_LOGS; ei++) {
        if (strcmp(idx->entries[ei].node_id, node_id) == 0) {
            results[count++] = idx->entries[ei];
        }
    }
    return count;
}

/* ============ 搜索增强 ============ */

int idx_search_time(const InvertedIndex *idx, const char *query,
                    LogEntry results[], double from, double to) {
    LogEntry tmp[MAX_ENTRIES];
    int n = idx_search(idx, query, tmp);
    int out = 0;
    for (int i = 0; i < n && out < MAX_ENTRIES; i++) {
        if (from > 0 && tmp[i].timestamp < from) continue;
        if (to   > 0 && tmp[i].timestamp > to)   continue;
        results[out++] = tmp[i];
    }
    return out;
}

int idx_search_or(const InvertedIndex *idx, const char *query,
                  LogEntry results[]) {
    char q_tokens[MAX_TOKENS][TOKEN_LEN];
    int q_count = tokenize(query, q_tokens, MAX_TOKENS);
    if (q_count == 0) return 0;

    bool seen[MAX_ENTRIES];
    memset(seen, 0, sizeof(seen));
    int res_count = 0;

    for (int qi = 0; qi < q_count && res_count < MAX_ENTRIES; qi++) {
        int bucket = hash_find(idx, q_tokens[qi]);
        if (bucket < 0) continue;
        for (int i = 0; i < idx->hash_counts[bucket]; i++) {
            int ei = idx->hash_lists[bucket][i];
            if (!seen[ei]) {
                seen[ei] = true;
                results[res_count++] = idx->entries[ei];
            }
        }
    }
    return res_count;
}

static int cmp_by_time_desc(const void *a, const void *b) {
    double ta = ((const LogEntry *)a)->timestamp;
    double tb = ((const LogEntry *)b)->timestamp;
    if (ta < tb) return 1;
    if (ta > tb) return -1;
    return 0;
}

/* ============ DOT 因果图可视化 ============ */

/* 转义 DOT 字符串中的特殊字符 */
static void dot_escape(const char *src, char *dst, int n) {
    int i = 0;
    while (*src && i < n - 2) {
        switch (*src) {
            case '"':  dst[i++] = '\\'; dst[i++] = '"'; break;
            case '\\': dst[i++] = '\\'; dst[i++] = '\\'; break;
            case '\n': dst[i++] = '\\'; dst[i++] = 'n'; break;
            case '{':  dst[i++] = '\\'; dst[i++] = '{'; break;
            case '}':  dst[i++] = '\\'; dst[i++] = '}'; break;
            default:   dst[i++] = *src; break;
        }
        src++;
    }
    dst[i] = '\0';
}

void causal_to_dot(const LogEntry entries[], int count, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "无法写入 %s\n", path);
        return;
    }

    fprintf(f, "digraph CausalGraph {\n");
    fprintf(f, "  rankdir=TB;\n");
    fprintf(f, "  node [shape=box, style=rounded, fontname=\"simsun\"];\n");
    fprintf(f, "  edge [color=\"#1F4E79\", penwidth=1.5];\n");
        fprintf(f, "  label=\"Causal Graph\";\n");
    fprintf(f, "  labelloc=t;\n");
    fprintf(f, "  fontsize=18;\n\n");

    /* 为每个节点分配颜色（按 node_id） */
    const char *colors[] = {"#FF6B6B", "#4ECDC4", "#45B7D1", "#FFA07A", "#98D8C8"};
    int ncolors = sizeof(colors) / sizeof(colors[0]);

    /* 第一遍：创建节点 */
    for (int i = 0; i < count; i++) {
        char safe_msg[256];
        dot_escape(entries[i].message, safe_msg, sizeof(safe_msg));
        /* 根据 node_id 分配颜色（简单哈希） */
        int ci = (entries[i].node_id[0] - 'A') % ncolors;
        if (ci < 0) ci = 0;
        fprintf(f, "  node%d [label=\"[%s] %s\\\\n%s\\\\nts:%.0f\", fillcolor=\"%s\", style=\"filled,rounded\"];\n",
                i, entries[i].node_id, entries[i].level, safe_msg, entries[i].timestamp, colors[ci]);
    }

    fprintf(f, "\n");

    /* 第二遍：根据 VC 画因果边 */
    for (int i = 0; i < count; i++) {
        const VectorClock *vc = &entries[i].vector_clock;
        for (int c = 0; c < vc->count; c++) {
            if (strcmp(vc->comps[c].node_id, entries[i].node_id) == 0)
                continue; /* 跳过自身分量 */

            int target_counter = vc->comps[c].counter;
            if (target_counter <= 0) continue;

            /* 找到对应节点的匹配条目（self 分量 == target_counter） */
            for (int j = 0; j < count; j++) {
                if (strcmp(entries[j].node_id, vc->comps[c].node_id) != 0)
                    continue;
                int self_ci = vc_get(&entries[j].vector_clock, entries[j].node_id);
                /* 自增过：找 self 分量等于 target_counter 的条目 */
                if (self_ci == target_counter) {
                    /* 避免平行/重复边 */
                    bool dup = false;
                    for (int k = 0; k < i; k++) {
                        const VectorClock *vck = &entries[k].vector_clock;
                        for (int cc = 0; cc < vck->count; cc++) {
                            if (strcmp(vck->comps[cc].node_id, entries[j].node_id) != 0) continue;
                            if (vck->comps[cc].counter == target_counter && k < j) { dup = true; break; }
                        }
                        if (dup) break;
                    }
                    if (!dup)
                        fprintf(f, "  node%d -> node%d;\n", j, i);
                    break;
                }
            }
        }
    }

    fprintf(f, "}\n");
    fclose(f);
    printf("  已生成 DOT 文件: %s\n", path);
    printf("  使用 Graphviz 渲染: dot -Tpng %s -o %s.png\n", path, path);
}

void idx_sort_by_time(LogEntry results[], int count) {
    qsort(results, count, sizeof(LogEntry), cmp_by_time_desc);
}

/* ============ 因果排序缓冲区 ============ */
void buf_init(CausalBuffer *buf) {
    memset(buf, 0, sizeof(*buf));
    vc_init(&buf->max_vc);
}

bool buf_can_deliver(const CausalBuffer *buf, const LogEntry *entry) {
    for (int i = 0; i < entry->vector_clock.count; i++) {
        const char *n = entry->vector_clock.comps[i].node_id;
        int ts = entry->vector_clock.comps[i].counter;
        int delivered = vc_get(&buf->max_vc, n);
        if (strcmp(n, entry->node_id) == 0) {
            /* 自己的节点：前一条事件 (ts-1) 必须已交付 */
            if (ts > 1 && ts - 1 > delivered)
                return false;
        } else {
            /* 其他节点：消息中声称的版本必须已交付 */
            if (ts > delivered)
                return false;
        }
    }
    return true;
}

void buf_mark_delivered(CausalBuffer *buf, const LogEntry *entry) {
    for (int i = 0; i < entry->vector_clock.count; i++) {
        int cur = vc_get(&buf->max_vc, entry->vector_clock.comps[i].node_id);
        if (entry->vector_clock.comps[i].counter > cur)
            vc_set(&buf->max_vc, entry->vector_clock.comps[i].node_id,
                   entry->vector_clock.comps[i].counter);
    }
}

int buf_add(CausalBuffer *buf, const LogEntry *entry,
            LogEntry delivered[MAX_ENTRIES]) {
    if (buf->buf_count >= MAX_ENTRIES) return 0;

    /* 加入缓冲区 */
    buf->buffer[buf->buf_count++] = *entry;
    int delivered_count = 0;

    /* 拓扑排序：反复扫描 */
    bool progress = true;
    while (progress) {
        progress = false;
        for (int i = 0; i < buf->buf_count; i++) {
            if (buf->buffer[i].sequence == -1) continue; /* 已交付标记 */
            if (buf_can_deliver(buf, &buf->buffer[i])) {
                /* 交付 */
                delivered[delivered_count++] = buf->buffer[i];
                buf_mark_delivered(buf, &buf->buffer[i]);
                buf->buffer[i].sequence = -1; /* 标记为已交付 */
                progress = true;
            }
        }
    }

    /* 压缩缓冲区（仅在有交付时才清理已交付条目） */
    if (delivered_count > 0) {
        int write = 0;
        for (int i = 0; i < buf->buf_count; i++) {
            if (buf->buffer[i].sequence != -1)
                buf->buffer[write++] = buf->buffer[i];
        }
        buf->buf_count = write;
    }
    return delivered_count;
}
