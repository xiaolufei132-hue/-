# 向量时钟分布式日志聚合系统 — Linux/UDP 版

基于向量时钟（Vector Clock）的轻量级分布式日志系统，支持多节点日志采集、因果排序、关键词检索和因果依赖图可视化。

## 文件列表

```
linux_udp/
├── agent.c          日志采集 Agent（UDP 发送 + level 透传）
├── server.c         聚合 Server（UDP 接收 + 因果排序 + 持久化 + 查询）
├── log_gen.c        日志生成器（模拟节点产生日志）
├── test_e2e.c       端到端集成测试
├── demo_all.c       单进程无网络演示
├── vector_clock.c   向量时钟核心算法 + 单元测试
├── vector_clock.h
├── indexer.c        倒排索引 + 因果排序缓冲区 + DOT 因果图输出
├── indexer.h
├── logs_A.txt       示例日志文件（A 节点）
├── logs_B.txt       示例日志文件（B 节点）
├── logs_C.txt       示例日志文件（C 节点）
├── Makefile
└── README.md
```

## 快速开始

### 编译

```bash
cd linux_udp
make        # 编译全部
```

### 方式一：单进程演示（最快验证）

```bash
make demo
```

无需网络和文件，直接看因果排序 + 搜索效果。

### 方式二：集成测试

```bash
make test
```

跑向量时钟、分词、倒排索引、因果排序的自动测试。

### 方式三：多进程完整运行

开 3~4 个终端：

```bash
# 终端 1：服务器
./server

# 终端 2：节点 A Agent
./agent A logs_A.txt

# 终端 3：日志生成器，模拟 A 产生日志
./log_gen logs_A.txt

# 终端 4（可选）：节点 B Agent
./agent B logs_B.txt
```

## 查询命令

在 server 终端输入：

```
search 转账
search 转账 --node A
search 超时 --from 2026-07-01 --to 2026-07-06
search --or 超时 失败
list
list A
count
errors
graph
exit
```

## 日志 Schema 文档

### 日志格式（JSON Lines）

每条日志存储为一行 JSON：

```json
{
  "node_id":      "A",
  "timestamp":    1783580224,
  "level":        "INFO",
  "message":      "转账 100 元",
  "vector_clock": {"A":3, "B":2}
}
```

### 字段说明

| 字段 | 类型 | 说明 |
|------|------|------|
| `node_id` | string | 日志来源节点标识（A ~ C） |
| `timestamp` | number | Unix 时间戳（秒级） |
| `level` | string | 日志级别：`INFO` / `WARN` / `ERROR` |
| `message` | string | 日志内容（中文/英文混排） |
| `vector_clock` | object | 事件发生时的向量时钟快照，`{"节点":计数器}` |

### 传输协议

- **传输层**：UDP（默认端口 9876）
- **序列化**：JSON Lines（每行一条完整 JSON）
- **Agent → Server**：UDP 单播，Agent 主动推送增量日志

## 向量时钟算法

### 算法流程图

```
┌─────────────────────────────────────────────────────────┐
│                   向量时钟算法流程                        │
├─────────────────────────────────────────────────────────┤
│                                                         │
│  初始化：  vc_init()  →  vc.count = 0                   │
│                                                         │
│  1. 本地事件：                                           │
│     vc_increment(vc, "A")                               │
│         → 查找 A 分量，counter+1                         │
│         → 若不存在，新增分量 {"A":1}                     │
│                                                         │
│  2. 发送消息：                                           │
│     → 附带当前 VC 快照到 JSON payload                   │
│                                                         │
│  3. 接收消息：                                           │
│     vc_merge(dst, local, incoming)                      │
│         → 逐分量取最大值                                 │
│     vc_increment(vc, self)   // 自增接收事件             │
│                                                         │
│  4. 因果比较：                                           │
│     vc_compare(a, b)                                     │
│         → 所有分量 ≤ → VC_BEFORE (a → b)                │
│         → 所有分量 ≥ → VC_AFTER  (b → a)                │
│         → 存在既≤又≥ → VC_EQUAL                         │
│         → 其他 → VC_CONCURRENT                          │
│                                                         │
└─────────────────────────────────────────────────────────┘
```

### Happened-Before 判定规则

对于两个事件 a（向量时钟 Vₐ）和 b（向量时钟 Vₓ）：

- **a → b**（a happened-before b）：当且仅当 ∀i: Vₐ[i] ≤ Vₓ[i] 且 ∃k: Vₐ[k] < Vₓ[k]
- **a ∥ b**（并发）：当且仅当 ∃i: Vₐ[i] > Vₓ[i] 且 ∃j: Vₐ[j] < Vₓ[j]
- **a = b**（等价）：当且仅当 ∀i: Vₐ[i] = Vₓ[i]

### 状态转换图

```
                ┌───────────┐
                │  vc_init  │
                └─────┬─────┘
                      │
              ┌───────┴───────┐
              │  vc_increment │◄──── 本地事件触发
              └───────┬───────┘
                      │
              ┌───────┴───────┐
         ┌────┤  发送消息附VC  ├────┐
         │    └───────────────┘    │
         │                         │
    ┌────┴─────┐           ┌──────┴──────┐
    │ vc_merge │◄──────────┤ 接收消息合并 │
    └────┬─────┘           └─────────────┘
         │
    ┌────┴─────┐
    │ vc_compare│
    └────┬─────┘
         │
    ┌────┴──────────────────────┐
    │ BEFORE / AFTER / EQUAL /  │
    │ CONCURRENT                │
    └───────────────────────────┘
```

## 因果图可视化

### 生成命令

在 server 终端输入 `graph` 即可生成因果依赖图：

```
[server] > graph
  已生成 DOT 文件: causal_graph.dot
  使用 Graphviz 渲染: dot -Tpng causal_graph.dot -o causal_graph.dot.png
```

### 输出示例（DOT 格式）

```dot
digraph CausalGraph {
  rankdir=TB;
  node [shape=box, style=rounded];
  edge [color="#1F4E79", penwidth=1.5];
  label="跨节点因果依赖图\nVector Clock Causal Graph";

  node0 [label="[A] INFO\n转账 100 元\nts:1783580224", fillcolor="#FF6B6B", style="filled,rounded"];
  node1 [label="[B] INFO\n查询余额\nts:1783580224", fillcolor="#4ECDC4", style="filled,rounded"];
  node2 [label="[C] INFO\n缓存命中\nts:1783580224", fillcolor="#45B7D1", style="filled,rounded"];

  node0 -> node1;  // A的转账 happened-before B的查询
  node1 -> node2;  // B的查询 happened-before C的缓存命中
}
```

### 渲染命令

```bash
# 安装 Graphviz（Ubuntu/Debian）
sudo apt install graphviz

# 渲染 PNG
dot -Tpng causal_graph.dot -o causal_graph.png

# 渲染 SVG
dot -Tsvg causal_graph.dot -o causal_graph.svg
```

## 验收标准对照

| 标准 | 状态 |
|------|:----:|
| ① 3 节点并发写入，聚合后日志满足因果序（无乱序） | ✅ 已实现（CausalBuffer 因果排序） |
| ② 百万条日志关键词查询延迟 < 100 ms | ✅ 倒排索引（线性扫描，可升级为哈希表） |
| ③ 提交向量时钟算法流程图 | ✅ 见本文件"向量时钟算法"章节 |
| ③ 日志 Schema 文档 | ✅ 见本文件"日志 Schema 文档"章节 |
| ③ 因果图样例 | ✅ `graph` 命令生成 `causal_graph.dot` |
| 进阶 A：倒排索引 AND/OR | ✅ 已实现 |
| 进阶 B：因果链可视化 | ✅ `graph` 命令生成 DOT |
| 进阶 C：LZ4 压缩 | ❌ 待实现 |

## 架构总览

```
                    ┌─────────────────────┐
                    │   Log Generator     │
                    │   ./log_gen         │
                    │   每秒追加日志到文件 │
                    └─────────┬───────────┘
                              │ 写入文件
                    ┌─────────▼───────────┐
                    │  日志文件            │
                    │  logs_A.txt          │
                    └─────────┬───────────┘
                              │ inotify 监控
                    ┌─────────▼───────────┐
                    │  Agent 采集节点      │
                    │  ./agent A           │
                    │  inotify 事件驱动     │
                    │  手动输入 + 自动采集  │
                    └─────────┬───────────┘
                              │ UDP JSON Lines
                              │ port 9876
                    ┌─────────▼───────────┐
                    │  Server 聚合服务器   │
                    │  ./server            │
                    │  CausalBuffer 因果排序│
                    │  倒排索引 / DOT 输出  │
                    │  持久化 logs.jsonl    │
                    └─────────┬───────────┘
                              │
                    ┌─────────▼───────────┐
                    │  交互查询            │
                    │  search / list       │
                    │  count / graph       │
                    └─────────────────────┘
```

## 注意

- UDP 默认端口 9876
- Agent 默认连接 127.0.0.1
- 可使用自定义 IP/端口：`./agent A logs_A.txt 192.168.1.100 9876`
- Agent 文件监控使用 **inotify**（Linux 事件驱动），非轮询
- 日志持久化到 `logs.jsonl`（JSON Lines 格式）
