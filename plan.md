# 多人联机实时战斗同步服务器（BattleServer）项目规划文档 v2

> **文档用途：** 本文档既是架构设计说明，也是交给实施 Agent 的工作说明书。第 0 章为 Agent 必读的执行约定；第 3～6 章为设计规格（实现必须遵守）；第 8 章为分阶段任务清单（按顺序执行，每阶段完成验收后再进入下一阶段）。
>
> **v2 主要变更（相对 v1）：** Session 引入 strand 保证线程安全；显式断线事件替代 `weak_ptr::lock()` 判定掉线；房间延迟销毁；RoomManager 串行化；输入按"一条输入 = 一个 Tick"消费以支持预测回滚；定时器防漂移；补充 NaN 校验、发送队列背压、心跳超时、协议消息；战斗逻辑与网络解耦（`BattleWorld`）便于单测；泄漏/竞争检测改在 WSL 下用 ASan/TSan；联调改用 Python 脚本；排期调整。

---

## 0. 实施 Agent 执行约定（必读）

### 0.1 工作环境（已配置完成，勿重复安装）

| 项 | 版本 / 位置 | 备注 |
| --- | --- | --- |
| OS | Windows + WSL2 `Ubuntu-22.04` | 工作区 `C:\DATA\Code\gameserver`，WSL 内路径 `/mnt/c/DATA/Code/gameserver` |
| Windows 编译器 | VS 2022 Build Tools，MSVC 14.44 | CMake 生成器使用 `Visual Studio 17 2022` |
| CMake / Ninja (Win) | 4.4.4 / 1.13.2 | winget 安装，在用户 PATH 中 |
| vcpkg | `C:\vcpkg`，环境变量 `VCPKG_ROOT=C:\vcpkg` | manifest 模式；已缓存 asio 1.38.2、protobuf 7.36.2(C++ 运行库 6.36.x 系)、abseil、gtest 1.18.0 |
| WSL 工具链 | g++ 11.4、clang 14、CMake 3.22、gdb、valgrind | |
| WSL 依赖（apt） | libasio-dev 1.18、libprotobuf-dev/protoc 3.12.4、libgtest-dev 1.11 | 版本较旧，代码须同时兼容 |
| Python | 3.14（`C:\Users\28055\AppData\Local\Python\bin`），已装 `protobuf` 7.36.2 | 用于联调脚本 |
| 参考工程 | `env_check/` | 已验证可在两端编译的最小 CMake 工程，搭骨架时直接参照，Phase 1 完成后可删除 |

### 0.2 环境注意事项

1. **网络代理：** 直连 GitHub 不稳定（curl error 35）。执行 vcpkg 安装/首次 configure 前设置：
   `$env:HTTP_PROXY="http://127.0.0.1:7897"; $env:HTTPS_PROXY=$env:HTTP_PROXY`
2. **Windows configure/build** 需要能访问 VS Installer（受限沙箱内会报 "could not find specified instance of Visual Studio"），此时需在非沙箱环境执行。
3. **新开的 shell 才能读取到更新后的 PATH**；若找不到 `cmake`，执行
   `$env:Path = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')`
4. **WSL 中 apt 安装** 需要 root：`wsl -d Ubuntu-22.04 -u root -- apt-get install -y <pkg>`（仅在确需新依赖时使用）。
5. **Protobuf 版本差异：** Windows 7.36 vs WSL 3.12。仅使用 proto3 基础特性（不用 `optional` 字段显式存在性、不用 editions），生成代码各自在本端构建目录生成，**严禁跨平台拷贝 `.pb.h/.pb.cc`**。
6. **FindProtobuf 差异：** 旧版 CMake 的 `protobuf_generate` 会把输出放进 `gen/proto/`，新版放进 `gen/`，CMake 中两个目录都要加入 include（参考 `env_check/CMakeLists.txt`）。

### 0.3 通用构建命令

```powershell
# Windows (Debug)
cmake --preset windows
cmake --build --preset windows
ctest --preset windows            # 运行单元测试
# Windows (Release, 压测用)
cmake --preset windows ; cmake --build --preset windows-release
```

```bash
# WSL: 在 /mnt/c/DATA/Code/gameserver 下执行
cmake --preset linux-asan && cmake --build --preset linux-asan && ctest --preset linux-asan
cmake --preset linux-tsan && cmake --build --preset linux-tsan && ctest --preset linux-tsan
cmake --preset linux-release && cmake --build --preset linux-release
```

### 0.4 编码规范

* C++17，禁止使用 C++20 特性（WSL 下 g++11 + 旧库需兼容）。
* 命名：类型 `PascalCase`，函数 `PascalCase`，成员变量 `snake_case_`（尾下划线），常量 `kPascalCase` 或 `ALL_CAPS`（统一放在 `Constants.h`）。
* 所有源文件 UTF-8；MSVC 使用 `/utf-8 /W4`，GCC/Clang 使用 `-Wall -Wextra`，**新代码不得引入新警告**。
* 禁止裸 `new/delete`；跨线程共享对象使用 `shared_ptr`；回调捕获 `shared_from_this()` 或 `weak_ptr`。
* 不使用异常做流程控制；Asio 一律使用 `asio::error_code` 重载。
* 每个 `.h` 用 `#pragma once`；命名空间 `bs`（BattleServer）。
* 日志统一使用 `common/Log.h` 宏，不直接 `std::cout`。

### 0.5 每阶段完成定义（Definition of Done）

1. 本阶段任务清单全部勾选；
2. Windows Debug 与 WSL `linux-asan` 均编译通过且无新增警告；
3. `ctest` 全部通过（WSL 下 ASan/UBSan 无报告）；从 Phase 3 起额外要求 `linux-tsan` 下测试无数据竞争报告；
4. 阶段验收标准达成，并在 `docs/progress.md` 记录：完成内容、验收命令及输出摘要、遗留问题；
5. `git commit -m "phase N: <摘要>"`。

---

## 1. 项目概述

### 1.1 项目背景与目标

实现一个**多人实时对战权威状态同步服务器（Authoritative State Synchronization Server）**：独立完成网络通信、协议编解码、多线程并发调度、固定帧率模拟及并发压测验证，作为熟悉游戏服务端技术流程的练手项目，同时具备可展示的工程规范。

### 1.2 核心功能范围

* **网络接入与传输：** 基于 Asio 异步模型处理并发 TCP 连接；自定义二进制帧（定长包头 + Protobuf 包体），解决粘包/半包；心跳与空闲超时；发送队列背压。
* **自动匹配与房间隔离：** 线程安全的匹配队列（支持取消匹配）；独立战斗房间生命周期（创建 → 运行 → 结算 → 延迟销毁）。
* **权威战斗主循环：** 服务端 20Hz（50ms/Tick）驱动移动校验、子弹步进、碰撞伤害判定，客户端只上报输入。
* **弱网平滑支持：** 输入序列号确认（`last_processed_seq`），"一条输入 = 一个 Tick" 的确定性消费规则，使客户端可做本地预测与回滚校正（Prediction & Reconciliation）以及远端插值（Interpolation）。
* **可观测性与压测：** 服务端周期性输出连接数、房间数、Tick 耗时（Avg/P99）；独立的异步机器人压测程序统计 RTT 与吞吐。

### 1.3 非目标（本期不做）

账号鉴权、断线重连、持久化存储、UDP/KCP、AOI、跨进程分布式部署。

---

## 2. 技术栈

| 类别 | 选型 | 说明 |
| --- | --- | --- |
| 语言 | C++17 | `shared_ptr/weak_ptr`、`std::atomic`、`std::variant`、`std::string_view` |
| 构建 | CMake ≥ 3.20 + CMakePresets | Windows 用 vcpkg manifest，WSL 用 apt 系统包 |
| 网络 | Standalone Asio（定义 `ASIO_STANDALONE`） | Proactor 模型：Windows 下为 IOCP，Linux 下以 epoll 模拟 |
| 序列化 | Protobuf (proto3) | |
| 单元测试 | GoogleTest + CTest | |
| 联调脚本 | Python 3 + protobuf | `tools/py_client.py` |
| 质量检测 | WSL：ASan + UBSan、TSan、valgrind（可选） | MSVC ASan 不支持泄漏检测，泄漏检测以 WSL 结果为准 |
| 可选客户端 | Unity 2022 LTS + `Google.Protobuf`（C#） | C# 包版本需与生成代码所用 protoc 版本匹配 |

---

## 3. 系统架构与并发模型

### 3.1 整体分层架构

```text
+-------------------------------------------------------------------+
|                  客户端 / 压测机器人 / Python 联调脚本               |
+---------------------------------+---------------------------------+
                                  | TCP (6 字节包头 + Protobuf)
                                  v
+-------------------------------------------------------------------+
|  网络接入层 (network/)                                              |
|  - TcpServer: acceptor + I/O 线程池, 每个连接绑定独立 strand         |
|  - Session: 读循环/写队列/心跳超时, 所有操作在自身 strand 上串行       |
|  - PacketDecoder/Encoder: 帧编解码 (与 Asio 无关, 可单测)            |
|  - SessionManager: 持有全部 Session 的 shared_ptr (所有权唯一来源)    |
+---------------------------------+---------------------------------+
                                  | MessageDispatcher 按 msg_id 路由
                                  v
+-------------------------------------------------------------------+
|  房间调度层 (room/)                                                 |
|  - RoomManager: 匹配队列 + 房间表, 所有操作在自身 strand 上串行        |
|  - BattleRoom: 独立 strand + steady_timer, 事件队列 (SafeQueue)      |
+---------------------------------+---------------------------------+
                                  | 每 Tick 调用
                                  v
+-------------------------------------------------------------------+
|  核心战斗层 (battle/)  —— 纯逻辑, 不依赖网络/线程, 可确定性单测        |
|  - BattleWorld: 实体容器, ApplyInput / Step / BuildSnapshot          |
|  - Physics: 向量运算、输入校验、圆形碰撞等无状态函数                  |
+-------------------------------------------------------------------+
```

### 3.2 线程模型与对象所有权

采用 **"I/O 线程池 + strand 串行化"** 模型。所有线程都运行同一个 `asio::io_context::run()`（线程数默认 `std::thread::hardware_concurrency()`，可由命令行指定）；需要串行的对象各自持有 strand，因此**不存在专用的逻辑线程，也不存在跨对象的大锁**。

| 对象 | 执行上下文 | 所有者 | 被谁弱引用 |
| --- | --- | --- | --- |
| `Session` | 自身 strand（socket 在 accept 时即绑定 `make_strand(io)`） | `SessionManager`（`shared_ptr`）+ 进行中的异步回调 | `RoomManager` 匹配队列、`BattleRoom` |
| `RoomManager` | 自身 strand | `main` / `Server` 单例 | `BattleRoom`（回调通知结束） |
| `BattleRoom` | 自身 strand + steady_timer | `RoomManager::rooms_`（`shared_ptr`） | `Session::room_`（`weak_ptr`） |
| `BattleWorld` | 仅在所属 BattleRoom 的 strand 内访问 | `BattleRoom`（值成员） | — |

**跨对象交互规则（强制）：**

1. 任何对象**只能在自己的 strand 上修改自身状态**；跨对象调用一律 `asio::post(target_strand, ...)` 或通过线程安全队列。
2. I/O 线程（Session strand）**严禁直接访问 `BattleWorld`**。玩家输入与离开事件封装为 `RoomEvent` 推入 `BattleRoom::events_`（`SafeQueue<RoomEvent>`，mutex + vector，Tick 时 `SwapAll()` 一次取空）。
3. `BattleRoom` 向玩家发送数据：`session->Send(buffer)`，`Send` 内部 `post` 到 Session strand 执行，可从任意线程调用。
4. `Session` 与房间的绑定（`room_`、`player_id` 已固定为 session_id）只能在 Session strand 上修改：RoomManager 通过 `session->BindRoom(weak_room)` / `UnbindRoom()`（内部 post）完成。
5. **RoomManager 是匹配状态的唯一权威**：Session 侧的状态（Lobby/Matching/InBattle）仅用于过滤非法消息；竞态（如取消匹配与匹配成功同时发生）以 RoomManager 的处理顺序为准，迟到的取消请求直接忽略。

### 3.3 关键生命周期

**连接关闭（任意原因：对端断开、读写错误、心跳超时、协议错误、发送队列溢出、服务器关闭）：**

```text
Session::Close(reason)            [Session strand, 幂等: closed_ 标志]
  ├─ 取消心跳定时器, socket.shutdown + close
  ├─ 若绑定了房间: room.lock() 成功 → room->PushEvent(PlayerLeft{player_id})
  ├─ post(RoomManager) → OnSessionClosed(session_id)   // 从匹配队列移除
  └─ SessionManager::Remove(session_id)                  // 释放所有权
```

> 不再依赖 `weak_ptr::lock()` 失败来判定掉线：只要还有未完成的异步回调持有 `shared_ptr`，Session 就不会析构，`lock()` 依然成功。

**房间结束：**

```text
BattleRoom::OnTick 检测到存活玩家 ≤ 1
  ├─ 广播 S2C_GAME_OVER, 状态置为 Finished, 取消定时器（不再调度下一 Tick）
  ├─ 对所有仍在线的 Session 调用 UnbindRoom()（回到 Lobby，可再次匹配）
  └─ post(RoomManager) → OnRoomFinished(room_id)   // RoomManager 在自身 strand 上 erase shared_ptr
```

> 房间**禁止在 `OnTick` 内销毁自身**；erase 发生在 RoomManager strand，若此时仍有回调持有 `shared_ptr`，房间在回调结束后自然析构。

**服务器优雅退出：** `asio::signal_set`（SIGINT/SIGTERM）→ 关闭 acceptor → RoomManager 停止所有房间 → SessionManager 关闭所有 Session → `work_guard.reset()` → `io.stop()` → join 所有线程。

---

## 4. 目录结构

仓库根目录即 `C:\DATA\Code\gameserver`。

```text
gameserver/
├── CMakeLists.txt                  # 顶层构建
├── CMakePresets.json               # windows / windows-release / linux-asan / linux-tsan / linux-release
├── vcpkg.json                      # Windows 依赖: asio, protobuf, gtest
├── .gitignore
├── plan.md                         # 本文档
├── README.md                       # 架构说明、编译指南、压测报告（Phase 7）
├── docs/
│   └── progress.md                 # 各阶段进度与验收记录
├── proto/
│   └── battle.proto
├── src/
│   ├── common/
│   │   ├── Constants.h             # 所有可调参数（端口、Tick、地图、数值、限制）
│   │   ├── Log.h / Log.cpp         # 线程安全日志宏 LOG_INFO/WARN/ERROR/DEBUG
│   │   ├── SafeQueue.h             # mutex + vector, Push / SwapAll
│   │   ├── Metrics.h / Metrics.cpp # 原子计数器 + Tick 耗时直方图
│   │   └── Time.h                  # NowMs() 等时间工具
│   ├── protocol/
│   │   ├── PacketCodec.h / .cpp    # PacketDecoder / EncodePacket（不依赖 Asio）
│   │   └── MsgTraits.h             # 消息类型 ↔ MsgID 映射模板（可选）
│   ├── network/
│   │   ├── Session.h / .cpp
│   │   ├── SessionManager.h / .cpp
│   │   └── TcpServer.h / .cpp
│   ├── battle/
│   │   ├── Entity.h                # PlayerEntity / BulletEntity
│   │   ├── Physics.h / .cpp        # Vec2 运算、SanitizeInput、碰撞判定
│   │   └── BattleWorld.h / .cpp    # 纯逻辑世界：AddPlayer/RemovePlayer/QueueInput/Step/BuildSnapshot
│   ├── room/
│   │   ├── RoomEvent.h             # std::variant<InputEvent, LeaveEvent>
│   │   ├── BattleRoom.h / .cpp
│   │   └── RoomManager.h / .cpp
│   └── server/
│       ├── MessageDispatcher.h / .cpp  # msg_id → handler, 按 Session 状态过滤
│       └── main.cpp                # 参数解析、组装、信号处理
├── bot/
│   └── BotClient.cpp               # 异步压测机器人
├── tests/
│   ├── test_codec.cpp
│   ├── test_safe_queue.cpp
│   ├── test_physics.cpp
│   ├── test_battle_world.cpp
│   └── test_integration.cpp        # 进程内起服务器 + 2 个客户端跑完整局（Phase 4）
└── tools/
    ├── gen_py_proto.ps1            # 生成 tools/gen/battle_pb2.py
    └── py_client.py                # 交互/脚本化联调客户端
```

**CMake 目标划分：**

| 目标 | 类型 | 内容 | 依赖 |
| --- | --- | --- | --- |
| `battle_proto` | STATIC | `battle.proto` 生成代码 | protobuf |
| `bs_core` | STATIC | common/ + protocol/ + battle/ | battle_proto |
| `bs_server_lib` | STATIC | network/ + room/ + server/（除 main.cpp） | bs_core, asio, Threads |
| `battle_server` | EXE | `src/server/main.cpp` | bs_server_lib |
| `bot_client` | EXE | `bot/BotClient.cpp` | bs_core, asio, Threads |
| `bs_tests` | EXE | `tests/*.cpp` | bs_server_lib, GTest::gtest_main |

---

## 5. 详细模块设计

### 5.1 帧格式与编解码（`protocol/PacketCodec`）

定长包头 + 变长包体，所有整数为**网络字节序（Big-Endian）**，用移位手工读写（不依赖 `htonl`，避免平台头文件差异）：

| 字段 | 字节 | 类型 | 说明 |
| --- | --- | --- | --- |
| `body_len` | 4 | `uint32_t` | 包体长度，**上限 `kMaxBodyLen = 65536`**，超限视为协议错误 → 断开连接 |
| `msg_id` | 2 | `uint16_t` | 对应 `battle::MsgID` |
| `body` | body_len | bytes | Protobuf 序列化字节，允许为 0 长度 |

```cpp
struct Packet { uint16_t msg_id; std::vector<uint8_t> body; };
using Buffer    = std::vector<uint8_t>;
using BufferPtr = std::shared_ptr<const Buffer>;

class PacketDecoder {
public:
    enum class Result { kOk, kNeedMore, kError };
    void   Feed(const uint8_t* data, size_t len);  // 追加到内部缓冲
    Result Next(Packet& out);                      // 尝试取出一个完整包
    size_t Buffered() const;
private:
    std::vector<uint8_t> buf_;
    size_t read_pos_ = 0;   // 已消费偏移; read_pos_ > buf_.size()/2 时整体前移压缩, 避免每包 erase
};

BufferPtr EncodePacket(uint16_t msg_id, const google::protobuf::MessageLite& msg);
BufferPtr EncodeRaw(uint16_t msg_id, const uint8_t* body, size_t len);  // 测试用
```

* 解码循环：`while ((r = dec.Next(pkt)) == kOk) dispatch(pkt); if (r == kError) Close(kProtocolError);`
* 未知 `msg_id`：记录 WARN 并丢弃，不断开（便于协议演进）。
* Protobuf 解析失败：视为协议错误，断开连接。
* 广播时**只编码一次**，得到的 `BufferPtr` 被所有 Session 共享。

### 5.2 Protobuf 协议（`proto/battle.proto`）

```protobuf
syntax = "proto3";
package battle;

enum MsgID {
    MSG_UNKNOWN          = 0;
    // 1000~1099 连接
    C2S_HEARTBEAT        = 1000;
    S2C_HEARTBEAT        = 1001;
    S2C_ERROR            = 1099;
    // 1100~1199 匹配
    C2S_JOIN_MATCH       = 1100;
    C2S_CANCEL_MATCH     = 1101;
    S2C_MATCH_SUCCESS    = 1102;
    // 2000~2099 战斗
    C2S_PLAYER_INPUT     = 2001;
    S2C_WORLD_SNAPSHOT   = 2002;
    S2C_GAME_OVER        = 2003;
    S2C_PLAYER_LEFT      = 2004;
}

enum ErrorCode {
    ERR_NONE             = 0;
    ERR_INVALID_STATE    = 1;   // 当前状态不允许该操作（如未在战斗中发送输入）
    ERR_ALREADY_MATCHING = 2;
    ERR_SERVER_BUSY      = 3;
}

enum GameOverReason {
    REASON_NONE          = 0;
    REASON_LAST_ALIVE    = 1;   // 仅剩一名存活
    REASON_OPPONENT_LEFT = 2;   // 其他玩家全部掉线
    REASON_DRAW          = 3;   // 同一 Tick 全部阵亡
    REASON_TIMEOUT       = 4;   // 超过最大对局时长
}

message Vec2 { float x = 1; float y = 2; }

message C2SHeartbeat { uint64 client_time_ms = 1; }
message S2CHeartbeat { uint64 client_time_ms = 1; uint64 server_time_ms = 2; }
message S2CError     { ErrorCode code = 1; string message = 2; }

message C2SJoinMatch   { string player_name = 1; }
message C2SCancelMatch { }

message PlayerInfo { uint32 player_id = 1; string player_name = 2; Vec2 spawn_pos = 3; }

message S2CMatchSuccess {
    uint32 room_id = 1;
    uint32 your_player_id = 2;
    uint32 tick_rate = 3;              // 20
    repeated PlayerInfo players = 4;   // 含自己
    Vec2 map_size = 5;                 // (100, 100)
}

message C2SPlayerInput {
    uint32 seq = 1;        // 客户端自增, 从 1 开始; 每个客户端 Tick(50ms) 发送一条
    Vec2 move_dir = 2;     // 模长 ≤ 1
    Vec2 aim_dir = 3;      // 任意非零向量, 服务端归一化
    bool is_fire = 4;
}

message PlayerState {
    uint32 player_id = 1;
    Vec2 pos = 2;
    Vec2 aim_dir = 3;
    int32 hp = 4;
    bool alive = 5;
    uint32 last_processed_seq = 6;     // 服务端已处理的该玩家最新输入序号
}

message BulletState { uint32 bullet_id = 1; uint32 owner_id = 2; Vec2 pos = 3; Vec2 vel = 4; }

message S2CWorldSnapshot {
    uint64 server_tick = 1;
    repeated PlayerState players = 2;
    repeated BulletState bullets = 3;
}

message S2CGameOver   { uint32 winner_id = 1; GameOverReason reason = 2; uint64 total_ticks = 3; }  // winner_id = 0 表示平局/无胜者
message S2CPlayerLeft { uint32 player_id = 1; }
```

**消息合法性（由 `MessageDispatcher` 按 Session 状态过滤）：**

| 消息 | 允许状态 | 非法时处理 |
| --- | --- | --- |
| `C2S_HEARTBEAT` | 任意 | — |
| `C2S_JOIN_MATCH` | Lobby | 回 `S2C_ERROR(ERR_ALREADY_MATCHING / ERR_INVALID_STATE)` |
| `C2S_CANCEL_MATCH` | Matching | 静默忽略 |
| `C2S_PLAYER_INPUT` | InBattle | 静默丢弃（结算后迟到的输入很常见） |

### 5.3 会话（`network/Session`）

```cpp
class Session : public std::enable_shared_from_this<Session> {
public:
    enum class State { kLobby, kMatching, kInBattle, kClosed };
    void Start();                                   // 启动读循环 + 心跳定时器
    void Send(BufferPtr buf);                       // 任意线程可调用 → post 到 strand
    void Close(CloseReason reason);                 // 任意线程可调用, 幂等
    void BindRoom(std::weak_ptr<BattleRoom> room);  // post 到 strand, 状态 → kInBattle
    void UnbindRoom();                              // post 到 strand, 状态 → kLobby
    uint32_t Id() const;                            // 全局自增, 同时作为 player_id
};
```

* **strand：** socket 构造于 `asio::make_strand(io)`，因此 `async_read_some` / `async_write` / 定时器的完成回调都自动在同一 strand 上执行；`Send/Close/BindRoom/UnbindRoom` 内部 `asio::post(socket_.get_executor(), ...)`。
* **读循环：** 固定 4KB 读缓冲 → `decoder_.Feed` → 循环 `Next` → `dispatcher.Dispatch(self, pkt)`；每次成功读取刷新 `last_recv_time_`。
* **写队列：** `std::deque<BufferPtr> write_queue_`。入队后若之前为空则 `DoWrite()`；`async_write` 完成回调中 `pop_front`，非空继续写。同一时刻最多一个未完成写操作。
* **背压：** `write_queue_.size() > kMaxPendingPackets (256)` 或累计字节 `> kMaxPendingBytes (1 MiB)` → `Close(kSendOverflow)`。
* **心跳：** 客户端每 `kHeartbeatIntervalMs = 2000` 发送 `C2S_HEARTBEAT`，服务端立即回 `S2C_HEARTBEAT`（回显 `client_time_ms`，供客户端算 RTT）；服务端心跳检查定时器每 1s 检查一次，`now - last_recv_time_ > kIdleTimeoutMs = 10000` → `Close(kIdleTimeout)`。任何数据包都算活跃。
* **关闭流程：** 见 3.3。`CloseReason` 记录到日志与 Metrics。

### 5.4 匹配与房间管理（`room/RoomManager`）

* 所有公开方法内部 `post` 到自身 strand：`JoinMatch(session, name)`、`CancelMatch(session_id)`、`OnSessionClosed(session_id)`、`OnRoomFinished(room_id)`、`StopAll()`。
* 匹配队列：`std::deque<MatchEntry{ std::weak_ptr<Session>, uint32_t id, std::string name }>`。每次 Join 后尝试成团：从队头取 `kPlayersPerRoom` 个**仍然有效**（`lock()` 成功且未关闭）的条目，失效条目直接丢弃。
* 成团后：创建 `BattleRoom`（`room_id` 自增），`rooms_[room_id] = room`，对每个 Session 调用 `BindRoom`，向各玩家发送 `S2C_MATCH_SUCCESS`，然后 `room->Start()`。
* 房间数上限 `kMaxRooms = 1000`，超限时回 `S2C_ERROR(ERR_SERVER_BUSY)`。

### 5.5 战斗房间（`room/BattleRoom`）

```cpp
using RoomEvent = std::variant<InputEvent /*player_id, C2SPlayerInput 解析后的值类型*/,
                               LeaveEvent /*player_id*/>;
class BattleRoom : public std::enable_shared_from_this<BattleRoom> {
public:
    void Start();                      // 记录 next_tick_time_ = now, 调度第一 Tick
    void PushEvent(RoomEvent ev);      // 任意线程, 写入 SafeQueue
    void Stop();                       // post 到 strand: 取消定时器, 状态 Finished
private:
    void ScheduleNextTick();
    void OnTick();
    SafeQueue<RoomEvent> events_;
    BattleWorld world_;
    std::unordered_map<uint32_t, std::weak_ptr<Session>> players_;
};
```

**防漂移定时：**

```cpp
void BattleRoom::ScheduleNextTick() {
    next_tick_time_ += kTickInterval;                     // 50ms, 基于理论时间点累加
    auto now = steady_clock::now();
    if (now - next_tick_time_ > 3 * kTickInterval) {      // 落后超过 3 帧: 放弃追帧, 重新对齐
        LOG_WARN(...); Metrics::TickOverrun();
        next_tick_time_ = now;
    }
    timer_.expires_at(next_tick_time_);
    timer_.async_wait(asio::bind_executor(strand_, [self = shared_from_this()](auto ec){ if (!ec) self->OnTick(); }));
}
```

**`OnTick` 流程（每 50ms，全部在房间 strand 上）：**

1. `auto t0 = steady_clock::now();`
2. **处理事件：** `events_.SwapAll()` → `InputEvent` 调用 `world_.QueueInput(pid, input)`；`LeaveEvent` 调用 `world_.RemovePlayer(pid)` 并广播 `S2C_PLAYER_LEFT`。
3. **模拟一步：** `world_.Step()`（见 5.6）。
4. **判定结束：** `world_.CheckGameOver()` 返回 `optional<GameOverInfo>`；或 `server_tick >= kMaxMatchTicks (3 分钟 = 3600 Tick)` 判 `REASON_TIMEOUT`（winner = HP 最高者，相同则 0）。
5. **快照广播：** `world_.BuildSnapshot()` → `EncodePacket` 一次 → 遍历 `players_`，`lock()` 成功者 `Send(buf)`。
6. 若结束：广播 `S2C_GAME_OVER` → 执行 3.3 的房间结束流程；否则 `ScheduleNextTick()`。
7. `Metrics::RecordTick(steady_clock::now() - t0)`。

### 5.6 战斗逻辑（`battle/BattleWorld` + `Physics`）

**基础常量（`Constants.h`）：**

| 常量 | 值 | 说明 |
| --- | --- | --- |
| `kTickRate` / `kDt` | 20 / 0.05f | |
| `kMapW` × `kMapH` | 100 × 100 | 坐标范围 `[0,100]` |
| `kPlayersPerRoom` | 2 | 可配置到 4~10 |
| `kPlayerHp` / `kPlayerRadius` / `kPlayerSpeed` | 100 / 0.5f / 6.0f | 每 Tick 最多移动 0.3 |
| `kFireCooldown` | 0.4f 秒（= 8 Tick） | 冷却用 **Tick 计数** 实现，避免浮点累计误差 |
| `kBulletSpeed` / `kBulletRadius` / `kBulletTtl` / `kBulletDamage` | 18.0f / 0.15f / 3.0f 秒（= 60 Tick）/ 20 | 每 Tick 位移 0.9 < 碰撞直径 2×(0.5+0.15)=1.3，不会穿透 |
| `kInputBufferMax` | 4 | 每玩家输入缓冲上限 |

> 若后续调大子弹速度使单 Tick 位移 ≥ 1.3，需改为"线段-圆"扫掠检测。

**出生点：** 以地图中心 (50,50) 为圆心、半径 25 的圆上均匀分布（2 人时即 (25,50) 与 (75,50)），初始朝向指向中心。

**输入消费规则（支持预测回滚的关键）：**

* 每个玩家维护 `std::deque<PlayerInput> input_buffer_`。`QueueInput` 时：
  1. 丢弃 `seq <= last_received_seq` 的输入（重复/乱序）；
  2. `SanitizeInput`：任一分量为 NaN/Inf → 丢弃整条输入；`|move_dir| > 1` → 归一化；`aim_dir` 模长 < 1e-4 → 沿用上次朝向，否则归一化；
  3. 入队；若缓冲长度 > `kInputBufferMax`，丢弃最旧的（限制积压延迟）。
* `Step()` 中**每个玩家每 Tick 恰好消费 1 条输入**：缓冲非空则弹出一条并令 `last_processed_seq = input.seq`；缓冲为空则**沿用上一条输入的 move_dir/aim_dir，但 `is_fire = false`**，`last_processed_seq` 不变。
* 由此客户端可以确定：seq 为 N 的输入恰好使自己移动 `move_dir * kPlayerSpeed * kDt`，收到 `last_processed_seq = N` 的快照后，以快照坐标为基准重放 seq > N 的本地输入即可完成校正。同时一 Tick 只走一步，天然防止"多发包加速"。

**`Step()` 内部顺序（确定性，便于单测）：**

1. 消费输入（如上），更新朝向；`fire_cd_ticks > 0` 则递减；若 `is_fire && fire_cd_ticks == 0 && alive` → 在 `pos + aim_dir * (kPlayerRadius + kBulletRadius)` 生成子弹，`vel = aim_dir * kBulletSpeed`，`fire_cd_ticks = 8`。
2. 移动玩家：`pos += move_dir * kPlayerSpeed * kDt`，钳制到 `[kPlayerRadius, kMapW - kPlayerRadius]`。
3. 移动子弹：`pos += vel * kDt`，`ttl_ticks--`；`ttl_ticks <= 0` 或出界 → 标记删除。
4. 碰撞：对每颗未删除子弹、每个存活玩家（`owner_id != player_id`），`DistSq <= (kPlayerRadius + kBulletRadius)^2` → `hp -= kBulletDamage`，子弹标记删除（一颗子弹只命中一次）。
5. `hp <= 0` → `alive = false`（同一 Tick 内可多人阵亡）。
6. 删除标记的子弹（`erase-remove`），`server_tick++`。

**`CheckGameOver()`：** 存活数 == 1 → 胜者为该玩家（`REASON_LAST_ALIVE`，若其他人都是掉线移除则 `REASON_OPPONENT_LEFT`）；存活数 == 0 → `winner_id = 0, REASON_DRAW`。

### 5.7 可观测性（`common/Metrics` + `Log`）

* `Log.h`：`LOG_INFO(fmt-like stream)` 宏，输出 `[时间][级别][线程id] 消息`，内部 mutex 保护；级别由命令行 `--log-level` 控制。
* `Metrics`（全局单例，全部 `std::atomic`，`memory_order_relaxed`）：
  * 计数：当前连接数、累计连接、各 `CloseReason` 计数、当前房间数、累计完成对局、收/发包数与字节数、TickOverrun 次数。
  * Tick 耗时直方图：`std::array<std::atomic<uint32_t>, 1000>`，每桶 10µs（覆盖 0~10ms），最后一桶为溢出桶；可计算 Avg/P50/P99/Max。
* 服务端独立 `steady_timer` 每 `kMetricsIntervalSec = 5` 秒打印一行汇总并重置窗口直方图。

### 5.8 压测机器人（`bot/BotClient.cpp`）

* **单进程异步模型**：一个 `io_context` + `--threads` 个线程，每个 Bot 是一个带 strand 的对象，**禁止一个机器人一个线程**。
* 命令行：`--host 127.0.0.1 --port 9000 --bots 500 --duration 600 --threads 4 --ramp 50`（每秒新建连接数）。
* 行为：连接 → `C2S_JOIN_MATCH` → 收到匹配成功后每 50ms 发送一条 `C2S_PLAYER_INPUT`（随机移动方向每 1s 变化一次，aim 指向对手最新位置，30% 概率开火）→ 每 2s 心跳 → 收到 `S2C_GAME_OVER` 后等待 1s 重新匹配（持续施压）。
* 统计：
  * **输入 RTT：** 记录 `seq → 发送时间`，收到快照中自己的 `last_processed_seq` 时计算 `now - send_time`（包含最多 1 Tick 的排队等待，属正常）。
  * **心跳 RTT：** 由 `S2C_HEARTBEAT` 回显时间计算。
  * 每 5s 打印：在线 Bot 数、对局中 Bot 数、累计完成对局、RTT Avg/P99、快照接收速率、错误/断线数；结束时输出汇总。

### 5.9 Python 联调客户端（`tools/py_client.py`）

* 生成代码：`tools/gen_py_proto.ps1` 调用 `build/windows/vcpkg_installed/x64-windows/tools/protobuf/protoc.exe --python_out=tools/gen -I proto proto/battle.proto`。
* 功能：`connect`、`join <name>`、`cancel`、`input <mx> <my> <ax> <ay> <fire>`、`heartbeat`、自动打印收到的消息；另提供 `--script` 模式（如 `python tools/py_client.py --scenario sticky` 一次性发送多包拼接/半包切分的数据，用于验证服务端拆包）。

---

## 6. 构建配置要点

* 顶层 `CMakeLists.txt` 以 `env_check/CMakeLists.txt` 为模板：Asio 先尝试 `find_package(asio CONFIG)`，失败则 `find_path(asio.hpp)` 建 INTERFACE 目标；Protobuf 先 CONFIG 后 MODULE；`protobuf_generate(... PROTOC_OUT_DIR gen)`，include 同时加入 `gen` 与 `gen/proto`。
* 公共编译设置 INTERFACE 目标：`ASIO_STANDALONE`；Windows 下 `_WIN32_WINNT=0x0A00`、`NOMINMAX`、`WIN32_LEAN_AND_MEAN`；MSVC `/utf-8 /W4 /permissive-`。
* `CMakePresets.json` 需包含：

| configure preset | 平台 | 生成器 | 说明 |
| --- | --- | --- | --- |
| `windows` | Windows | VS 17 2022 (x64) + vcpkg toolchain | build presets：`windows`（Debug）、`windows-release`（Release） |
| `linux-asan` | Linux | Ninja | Debug + `-fsanitize=address,undefined -fno-omit-frame-pointer` |
| `linux-tsan` | Linux | Ninja | Debug + `-fsanitize=thread` |
| `linux-release` | Linux | Ninja | Release `-O2`，压测用 |

* 同时提供对应的 `testPresets`（`output.outputOnFailure = true`）。
* 测试中用 `gtest_discover_tests`。

---

## 7. 数据流时序（参考）

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Session(strand)
    participant M as RoomManager(strand)
    participant R as BattleRoom(strand)
    C->>S: C2S_JOIN_MATCH
    S->>M: post JoinMatch
    M->>M: 凑满 2 人, 创建房间
    M->>S: BindRoom (post)
    M->>C: S2C_MATCH_SUCCESS
    M->>R: Start()
    loop 每 50ms
        C->>S: C2S_PLAYER_INPUT(seq)
        S->>R: PushEvent(InputEvent)
        R->>R: SwapAll → Step → Snapshot
        R->>S: Send(snapshot BufferPtr)
        S->>C: S2C_WORLD_SNAPSHOT(last_processed_seq)
    end
    R->>C: S2C_GAME_OVER
    R->>S: UnbindRoom (post)
    R->>M: post OnRoomFinished
```

---

## 8. 分阶段实施任务清单

> 每个阶段都给出：目标 / 任务清单 / 产出文件 / 验收标准与命令。Agent 应严格按顺序执行，每阶段结束按 0.5 的完成定义提交。时间为参考值。

### Phase 0：仓库初始化（0.5h）

**任务：**
- [x] `git init`；完善 `.gitignore`（`build/`、`vcpkg_installed/`、`.vs/`、`.vscode/`、`tools/gen/`、`__pycache__/`）。
- [x] 创建 `docs/progress.md`（模板：阶段 / 完成日期 / 验收命令 / 结果摘要 / 遗留问题）。
- [x] 首次提交（包含 `plan.md`、`env_check/`）。

**验收：** `git log` 有首个提交。

### Phase 1：工程骨架 + 协议 + 编解码（Day 1）

**任务：**
- [x] 按第 4、6 章编写顶层 `CMakeLists.txt`、`CMakePresets.json`（含 test presets）、`vcpkg.json`。
- [x] 编写 `proto/battle.proto`（第 5.2 节，原样）。
- [x] 实现 `common/Constants.h`、`common/Log.h/.cpp`、`common/Time.h`。
- [x] 实现 `protocol/PacketCodec.h/.cpp`（第 5.1 节）。
- [x] `src/server/main.cpp` 暂为占位：打印版本与配置后退出。
- [x] `tests/test_codec.cpp`：
  - 单包编解码往返；0 长度包体；
  - **随机切分测试**：随机生成 10,000 个包（随机 msg_id、随机 0~4KB 包体），拼接成一个字节流，再按随机长度（1~8192 字节）切片依次 `Feed`，验证解出的序列与原序列逐字节一致；
  - 逐字节喂入（每次 1 字节）测试；
  - `body_len = 65537` 返回 `kError`；
  - 大端字节序校验（手工构造字节与预期比对）。
- [x] 删除 `env_check/`（确认新工程两端都能编译后）。

**验收：**
```text
Windows: cmake --preset windows && cmake --build --preset windows && ctest --preset windows   → 全部通过
WSL:     cmake --preset linux-asan && cmake --build --preset linux-asan && ctest --preset linux-asan → 全部通过, 无 ASan 报告
```

### Phase 2：网络层（Day 2）

**任务：**
- [x] `common/SafeQueue.h`（`Push(T)`、`std::vector<T> SwapAll()`、`Size()`）+ `tests/test_safe_queue.cpp`（4 个生产线程各推 100,000 条，消费线程循环 SwapAll，最终总数与内容校验和正确）。
- [x] `network/Session`（第 5.3 节：strand、读循环、写队列、背压、心跳超时、幂等 Close）。
- [x] `network/SessionManager`（mutex + `unordered_map<uint32_t, shared_ptr<Session>>`，`Add/Remove/CloseAll/Count`）。
- [x] `network/TcpServer`（acceptor、`async_accept(make_strand(io))`、`SO_REUSEADDR`、`TCP_NODELAY`、I/O 线程池、`Stop()`）。
- [x] `server/MessageDispatcher`：本阶段只处理 `C2S_HEARTBEAT` → 回 `S2C_HEARTBEAT`。
- [x] `common/Metrics` 基础计数（连接数、收发包）+ 5s 周期打印。
- [x] `main.cpp`：参数 `--port 9000 --io-threads N --log-level info`；`signal_set` 优雅退出。
- [x] `tools/gen_py_proto.ps1` 与 `tools/py_client.py`（连接、心跳、粘包/半包场景脚本）。
- [x] `tests/test_integration.cpp`（第一部分）：进程内启动 TcpServer（端口 0 / 随机端口），用 Asio 同步 socket 客户端发送心跳，验证收到回包；验证 10s 不发包被断开（测试中可通过构造参数把超时改为 500ms）；验证超长 body_len 被断开。

**验收：**
- 服务端运行时，`python tools/py_client.py --scenario sticky` 与 `--scenario half` 均正确收到全部心跳回包。
- 同时开 50 个 Python/Bot 心跳连接，然后全部关闭，Metrics 中当前连接数回到 0。
- WSL `linux-asan`：测试通过，进程退出时 LeakSanitizer 无报告。
- WSL `linux-tsan`：测试通过，无 data race 报告。

### Phase 3：匹配与房间框架（Day 3）

**任务：**
- [x] `battle/Entity.h`、`battle/Physics.h/.cpp`（Vec2 运算、`SanitizeInput`、钳制、碰撞判定），本阶段先实现移动相关。
- [x] `battle/BattleWorld`：`AddPlayer/RemovePlayer/QueueInput/Step(仅移动)/BuildSnapshot`。
- [x] `room/RoomEvent.h`、`room/BattleRoom`（strand、防漂移定时器、事件队列、快照广播、Stop）。
- [x] `room/RoomManager`（第 5.4 节：匹配、取消、断线清理、房间表、延迟销毁）。
- [x] Dispatcher 接入 `C2S_JOIN_MATCH` / `C2S_CANCEL_MATCH` / `C2S_PLAYER_INPUT`，按 5.2 合法性表过滤。
- [x] Session 关闭时投递 `LeaveEvent` 与 `OnSessionClosed`（第 3.3 节）。
- [x] `tests/test_physics.cpp`：归一化、NaN/Inf 丢弃、零向量 aim 沿用、边界钳制。
- [x] `tests/test_battle_world.cpp`（移动部分）：
  - 连续 20 条 `move=(1,0)` 输入 → 20 Tick 后 x 增加 6.0（误差 < 1e-4）；
  - 一次塞入 10 条输入 → 缓冲只保留 4 条，且每 Tick 只走一步；
  - 无输入时沿用上次 move_dir；`last_processed_seq` 正确；
  - 重复/乱序 seq 被丢弃；`move=(100,0)` 被归一化。
- [x] Metrics 增加房间数、Tick 耗时直方图。

**验收：**
- 两个 `py_client` 加入匹配 → 都收到 `S2C_MATCH_SUCCESS`，之后持续收到快照；客户端统计相邻快照到达间隔均值 50ms ± 5ms，且 `server_tick` 连续无跳号。
- 匹配中的客户端取消或断开后，不会被匹配进房间。
- 对局中一方断开 → 另一方收到 `S2C_PLAYER_LEFT`（结束判定在 Phase 4 完成）。
- `linux-tsan` 下全部测试无竞争报告。

### Phase 4：战斗逻辑闭环（Day 4）

**任务：**
- [x] `BattleWorld` 补全：开火与冷却（Tick 计数）、子弹步进/TTL/出界、碰撞伤害、阵亡、`CheckGameOver`。
- [x] `BattleRoom`：结束判定（含超时）、`S2C_GAME_OVER`、UnbindRoom、`OnRoomFinished`。
- [x] `tests/test_battle_world.cpp`（战斗部分）：
  - 冷却：连续 20 Tick 按住开火 → 恰好生成 3 颗子弹（第 0、8、16 Tick）；
  - 子弹 TTL 60 Tick 后消失；出界即消失；
  - 两人相距 10、互相瞄准、一方开火 → 预期 Tick 数内命中，HP 减 20，子弹消失；
  - 子弹不会命中自己；
  - 5 次命中 → 阵亡 → `CheckGameOver` 返回胜者与 `REASON_LAST_ALIVE`；
  - 同一 Tick 双方同时阵亡 → `winner_id = 0, REASON_DRAW`；
  - 移除玩家 → `REASON_OPPONENT_LEFT`。
- [x] `tests/test_integration.cpp`（第二部分）：进程内起服务器 + 2 个脚本化客户端（一个站桩，一个瞄准射击），断言完整流程：匹配 → 快照 → 命中 → `S2C_GAME_OVER(winner=射击者)` → 房间数回到 0 → 两客户端可再次匹配。

**验收：** 完整跑通"匹配 → 移动射击 → 命中扣血 → 击杀结算 → 房间销毁 → 再次匹配"；ASan/TSan 全通过。

### Phase 5：压测机器人与性能验证（Day 5）

**任务：**
- [x] 实现 `bot/BotClient.cpp`（第 5.8 节）。
- [x] 构建 Release：`windows-release` 与 `linux-release`。
- [x] 压测场景（服务器与机器人同机运行，WSL 下先执行 `ulimit -n 8192`）：
  1. 冒烟：`--bots 20 --duration 60`；
  2. 目标：`--bots 500 --duration 600`（250 个并发房间，持续重新匹配）；
  3. 加压（可选）：`--bots 2000 --duration 120`，记录拐点。
- [x] 采集指标：服务端 Tick Avg/P99/Max、TickOverrun 次数、CPU%、RSS 起止及峰值（Windows 任务管理器 / `Get-Process`；WSL `ps -o rss,pcpu`）；Bot 侧 RTT Avg/P99、错误数。
- [x] 在 `linux-asan` 构建下跑 `--bots 100 --duration 120`，退出后无泄漏报告；在 `linux-tsan` 下跑 `--bots 50 --duration 60`，无竞争报告。

**验收（Release 构建）：**
- 500 Bot 连续 10 分钟：服务端无崩溃、无死锁，所有 Bot 无异常断线；
- Tick 耗时 `Avg < 1.5ms`、`P99 < 5ms`，TickOverrun = 0；
- 10 分钟内 RSS 在前 1 分钟预热后无持续增长（末值与第 2 分钟值相差 < 10%）。

### Phase 6（可选）：Unity 演示客户端（Day 6）

**任务：**
- [x] Unity 工程（放在独立目录 `unity_client/`，不纳入 CMake；使用本地 Unity 6000.6.12f1）。
- [x] 用与 `Google.Protobuf` NuGet 包版本匹配的 protoc（36.2 / 3.36.2）生成 C# 代码；C# 实现相同的 6 字节帧编解码。
- [x] 本地玩家：预测 + 收到快照后按 `last_processed_seq` 回滚重放；远端玩家：缓冲 100ms 的快照插值。
- [ ] 录制 1~2 分钟双开对战视频。

**验收：** 画面无明显瞬移；在网络模拟（如 clumsy 加 100ms 延迟）下本地操作仍跟手。

### Phase 7：文档与交付（Day 7）

**任务：**
- [ ] `README.md`：项目简介、架构图（可引用第 3 章）、线程模型说明、协议表、编译步骤（Windows/WSL）、运行方式、压测环境与结果表格、已知限制与后续计划。
- [ ] 整理 `docs/progress.md`。
- [ ] 推送 GitHub（由用户确认后执行）。

**验收：** 按 README 从零在新目录 clone 后能完成编译与测试。

---

## 9. 压测指标与优化预案

### 9.1 压测记录模板（写入 README）

| 场景 | Bot 数 | 房间数 | 时长 | Tick Avg | Tick P99 | Tick Max | 输入 RTT Avg/P99 | CPU | RSS 起/峰/止 | 异常断线 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 冒烟 | 20 | 10 | 1min | ~0.05ms | 0.15~0.9ms | 1.99ms | 49.57ms / 51ms | 4.8% | 6.3 / 6.9 / 6.9 MB | 0 |
| 目标 | 500 | 250 | 10min | ~0.025ms | ~0.15ms | 1.31ms | 49.60ms / 50ms | ~71% | 6.3 / 10.9 / 10.9 MB | 0 |
| 加压（可选） | 2000 | 1000 | 2min | (未测) | | | | | | |

> 说明：输入 RTT = 发送输入到收到包含该 seq 确认的快照，本机回环下理论值约为 0~50ms（取决于输入到达时距下一 Tick 的时间），平均约 25ms 属正常。

### 9.2 进阶优化方向（后续迭代）

* **对象池：** 子弹实体与发送缓冲复用，减少高频分配。
* **快照增量压缩：** 仅发送变化字段 / 基于上次确认快照做 delta。
* **AOI 九宫格：** 大地图多人模式下只广播视野内实体。
* **KCP / UDP：** 抽象 `ISession` 接口，引入 KCP 解决 TCP 队头阻塞。
* **房间分片：** 房间按哈希固定到某个 `io_context`（one loop per thread），减少 strand 调度开销与缓存失效。
