# AI Smart AC Assistant — 项目架构、红外原理与二次开发学习手册

> **配套互动网页**：用浏览器直接双击打开本仓库的 [docs/learning_hub.html](learning_hub.html)（**100% 离线可用，无需联网**），可体验：
> - 可点击模块架构图 + 4 个真实运行场景的全链路动画与模拟 320×172 ST7789 屏幕；
> - 实时格力 8 字节协议编码器 + 38 kHz 双通道示波器；
> - 示波器脉冲侦探 / 格力校验和拼装台 / 项目排障 6 关互动小游戏。

---

## 1. 硬件总览与引脚隔离原则

本项目基于 **微雪 ESP32-S3-LCD-1.47B**（`ESP32-S3R8`：16 MB QIO Flash + 8 MB Octal PSRAM，自带 1.47 寸 172×320 IPS 屏幕与原生 USB Type-C），由于开发板**无板载红外器件**，通过排针 `U2` 外接红外发射模块与 38 kHz 红外接收头。

![ESP32-S3 硬件接线总览](assets/esp32s3_hardware_overview.jpg)

### 关键引脚速查（定义于 `Firmware/components/board_config/include/board_config.h`）

| 外设 / 功能 | GPIO 引脚 | 电气与工程注意事项 |
| --- | --- | --- |
| 外接红外发射 (`IR TX`) | `GPIO4`（Kconfig 可改） | 高电平有效，**必须经三极管/MOSFET 驱动**，禁止 GPIO 裸驱 LED |
| 外接红外接收 (`IR RX`) | `GPIO5`（Kconfig 可改） | 38 kHz 一体化接收头（如 VS1838B/TSOP4838），低电平有效；供电建议串联 100 Ω + 并联 4.7 µF 滤波防 Wi-Fi 干扰 |
| 板载 ST7789V3 LCD | `39, 40, 41, 42, 45, 46` | SPI2 40 MHz DMA；`GPIO46` 高电平有效 PWM 背光；屏幕为 Normally-black IPS 需开启反色且行偏移 34 px |
| 原生 USB Type-C | `GPIO19, GPIO20` | 同时承担烧录、串口日志、USB Console 交互命令与内置 JTAG |
| 二期 QMI8658A IMU | `47, 48, 12, 13` | 已预留（I2C 地址 `0x6B`），供第二阶段监测空调真实运行振动/送风 |
| 板载 TF 卡 / RGB / 电池 | `14~18, 21` / `38` / `1` | 板载占用，严禁复用 |
| **硬件禁区** | `GPIO3`, `GPIO26~37` | `GPIO3` 为 JTAG Strapping 引脚；`GPIO26~37` 为内部 Flash/Octal PSRAM 占用 |

---

## 2. 系统总体架构（Mermaid 流程图）

整个固件采用 **ESP-IDF 组件化 + 单队列写者（Actor）+ 快照状态仓库** 的分层架构。各模块之间通过回调与结构体契约解耦，互不循环依赖：

```mermaid
flowchart TB
    subgraph L1["1. 网络与交互输入层"]
        WIFI["wifi_manager\nSTA 指数退避重连 + 双 SNTP"]
        MQTT["mqtt_service + mqtt_codec\nQoS1 cmd / ack / state / LWT"]
        CLI["cli_console\nUSB Serial/JTAG REPL"]
        BTN["BOOT 物理按键 (GPIO0)\n50ms 定时器防抖"]
    end

    subgraph L2["2. 核心控制、状态与存储层"]
        ACMGR["ac_manager (ac_ctrl_task, prio 6)\n单队列串行执行 · 校验 · 幂等去重 · 喂狗"]
        STATE["state_manager\nMutex 全局快照 + 订阅者广播"]
        NVS["config_store\nNVS + ROM CRC32 + 写缓存去重"]
    end

    subgraph L3["3. 协议编解码与 UI 层"]
        PROTO["ac_protocol\n协议无关接口 + 格力 YAW1F / YBOFB"]
        UI["ui_manager (LVGL 9, prio 4)\n100ms 节流刷屏 + 预留三期 ui_mode_t"]
    end

    subgraph L4["4. ESP32-S3 硬件外设驱动层"]
        IRTX["ir_driver · RMT TX\nGPIO4 · 38kHz 33% 载波"]
        IRRX["ir_driver · RMT RX (DMA)\nGPIO5 · 30ms 空闲截断"]
        LCD["lcd_driver · ST7789V3\nSPI2 40MHz DMA + GPIO46 背光"]
    end

    WIFI -->|"IP 上下线回调"| MQTT
    MQTT -->|"ac_command_t"| ACMGR
    CLI -->|"ac_command_t / 切协议"| ACMGR
    BTN -->|"电源翻转指令"| ACMGR

    ACMGR -->|"encode(ac_state_t)"| PROTO
    PROTO -->|"70对微秒脉冲"| IRTX
    ACMGR -->|"更新目标与指令状态"| STATE
    ACMGR -->|"状态变化时落盘"| NVS
    NVS -.->|"开机恢复状态"| STATE

    STATE -->|"释放锁后异步通知"| UI
    ACMGR -->|"发布 ACK & retained state"| MQTT
    UI -->|"双缓冲 DMA 刷屏"| LCD
    IRRX -->|"ISR -> Queue -> 解码回调"| CLI
```

### 为什么这样设计？（3 个核心工程考量）

1. **为什么所有控制指令都要进 `ac_manager` 单队列串行执行？**
   MQTT、串口 CLI、物理按键可能在同一毫秒发出指令。通过 `s_work_queue` 收敛到单一任务 `ac_ctrl_task` 顺序处理，天然消除了“红外发码打架”、“部分字段合并竞态”和“NVS 并发写入”三类疑难并发 Bug。
2. **为什么 `state_manager` 通知监听器前一定要先释放互斥锁？**
   如果持锁调用回调函数，一旦回调内部再调用 `state_manager_get_snapshot()` 或去抢 UI 锁，极易引发死锁。先复制栈上快照、释放 `s_mutex`、再循环调用回调是嵌入式观察者模式的标准防死锁写法。
3. **为什么 `ac_protocol` 与 `ac_cmd_validator` 不依赖 FreeRTOS？**
   剥离硬件依赖后，核心协议编解码与校验逻辑可以直接在电脑上用 `gcc -std=c99 -Werror` 秒级运行单元测试（`Firmware/host_tests/test_phase1.c`），不必每次改算法都烧录板子。

---

## 3. 核心业务时序图与状态机

### 3.1 MQTT 远程控制全链路时序

```mermaid
sequenceDiagram
    participant App as 手机 / 上位机 / AI Agent
    participant Broker as MQTT Broker
    participant MQTT as mqtt_service
    participant ACMgr as ac_manager (ac_ctrl_task)
    participant Proto as ac_protocol_gree
    participant RMT as ir_driver (RMT TX)
    participant State as state_manager & NVS
    participant UI as ui_manager (LVGL 9)

    App->>Broker: PUB home/ac/cmd (JSON + command_id)
    Broker->>MQTT: QoS 1 投递
    MQTT->>MQTT: mqtt_codec_parse_command() 严格类型解析
    MQTT->>ACMgr: ac_manager_submit_command() 入队
    ACMgr->>ACMgr: 去重检查 -> 有效期检查 -> 范围校验 -> 合并补丁
    ACMgr->>Proto: encode(merged_state)
    Proto-->>ACMgr: 70 对 (mark_us, space_us)
    ACMgr->>RMT: ir_tx_send_pulses(38kHz, 33%)
    RMT-->>ACMgr: 硬件发送完成 (~140ms)
    ACMgr->>State: 记录去重ID + 更新目标状态 + NVS 落盘
    State->>UI: ui_manager_request_refresh() 标记 s_dirty
    UI->>UI: 100ms 定时器刷新 320x172 ST7789 屏幕
    ACMgr->>MQTT: 发布 home/ac/ack ("ok") & home/ac/state (retained)
    MQTT->>Broker: 非阻塞 enqueue 上报
    Broker->>App: 收到执行回执与最新状态
```

### 3.2 Wi-Fi 指数退避重连状态机

```mermaid
stateDiagram-v2
    [*] --> Unconfigured: NVS 无凭据
    Unconfigured --> Connecting: CLI 执行 wifi set
    [*] --> Connecting: NVS 加载凭据成功
    Connecting --> Connected: IP_EVENT_STA_GOT_IP (重置退避=2s, 启动双SNTP)
    Connecting --> BackoffWait: WIFI_EVENT_STA_DISCONNECTED
    Connected --> BackoffWait: 路由器断电 / 信号丢失 (通知 MQTT 停止)
    BackoffWait --> Connecting: esp_timer 到期 (2s -> 4s -> 8s -> 16s -> 30s)
    Connected --> Unconfigured: CLI 执行 wifi clear
    BackoffWait --> Unconfigured: CLI 执行 wifi clear
```

---

## 4. 深入浅出：空调红外通信原理与格力协议拆解

![红外通信 38kHz 调制与接收链路](assets/ir_communication_diagram.jpg)

### 4.1 物理层：38 kHz 载波与一体的 3 脚接收头
1. **发射端（`ir_tx.c`）**：
   - 环境光（太阳光、白炽灯）中含有大量持续红外辐射。因此发射管不能常亮，而是在需要发送 **Mark（有信号）** 时，用 **38 kHz、33% 占空比**的高频方波闪烁 940 nm 红外 LED（每周期 26.3 µs，亮 8.7 µs / 灭 17.6 µs）。
   - 在 **Space（无信号）** 期间完全关闭载波。
   - ESP32-S3 的 **RMT TX 外设**直接由硬件计数器以 `1 MHz`（`1 tick = 1 µs`）输出 Mark/Space 时长并硬件叠加 38 kHz 载波，不受 Wi-Fi 中断抢占影响。
2. **接收端（`ir_rx.c`）**：
   - 外接的 VS1838B / TSOP4838 内部集成光敏二极管、38 kHz 带通滤波器和解调器：收到 38 kHz 载波时输出**低电平（Active-Low）**，空闲时输出**高电平**。
   - 格力帧内部有两个数据块，中间间隔 **19.98 ms**；ESP32-S3 RMT 15 位计数器在 1 MHz 下最大可计 **32.767 ms**。因此 `ir_rx.c` 将空闲结束阈值设为 **30 ms**（`19.98 ms < 30 ms < 32.767 ms`），既不会误把一帧拆成两半，又不会触发硬件寄存器溢出。

### 4.2 链路层：格力 8 字节（70 对脉冲）帧格式

格力空调采用 **脉冲距离编码（Pulse Distance Encoding）**，每个字节按 **LSB-first（低位 Bit 0 先发，高位 Bit 7 后发）** 传输：

| 组成部分 | 脉冲对数量 | Mark (µs) | Space (µs) | 含义说明 |
| --- | --- | --- | --- | --- |
| 引导头 (Header) | 1 | `9000` | `4500` | 唤醒空调红外接收机并校准 AGC 增益 |
| 数据块 1 (`raw[0..3]`) | 32 | `620` | `540` (逻辑 0) / `1600` (逻辑 1) | 4 字节共 32 bit，LSB-first |
| 块 1 尾码 (Footer) | 3 | `620` | `540, 1600, 540` | 固定 3 bit `0b010`（LSB 先发：0, 1, 0） |
| 块间分隔 (Separator) | 1 | `620` | `19980` | 约 20 ms 静音间隔 |
| 数据块 2 (`raw[4..7]`) | 32 | `620` | `540` (逻辑 0) / `1600` (逻辑 1) | 后 4 字节共 32 bit（含扫风、节能、校验和） |
| 结束脉冲 (Stop) | 1 | `620` | `0` | 标示最后一个 bit 结束 |

### 4.3 协议层：8 字节位域映射与校验和算法（`ac_protocol_gree.c`）

| 字节 | Bit 7 | Bit 6 | Bit 5 | Bit 4 | Bit 3 | Bit 2 | Bit 1 | Bit 0 |
| --- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `raw[0]` | `Sleep` | `SwingAuto` | `Fan[1]` | `Fan[0]` | `Power` | `Mode[2]` | `Mode[1]` | `Mode[0]` |
| `raw[1]` | `0` | `0` | `0` | `0` | `Temp[3]` | `Temp[2]` | `Temp[1]` | `Temp[0]` (`温度-16`) |
| `raw[2]` | `XFan` | `ModelA` (1=YAW1F, 0=YBOFB) | `Light` | `Turbo` | `0` | `0` | `0` | `0` |
| `raw[3]` | `0` | `1` | `0` | `1` | `0` | `0` | `0` | `0` （固定 `0x50`） |
| `raw[4]` | `0` | `SwingH[2]` | `SwingH[1]` | `SwingH[0]` | `SwingV[3]` | `SwingV[2]` | `SwingV[1]` | `SwingV[0]` |
| `raw[5]` | `0` | `0` | `1` | `0` | `0` | `0` | `0` | `0` （固定 `0x20`） |
| `raw[6]` | `0` | `0` | `0` | `0` | `0` | `0` | `0` | `0` （保留 `0x00`） |
| `raw[7]` | `Chk[3]` | `Chk[2]` | `Chk[1]` | `Chk[0]` | `0` | `Econo` | `0` | `0` |

**校验和公式**（写入 `raw[7]` 高 4 位）：
```c
checksum = (10
            + (raw[0] & 0x0F) + (raw[1] & 0x0F) + (raw[2] & 0x0F) + (raw[3] & 0x0F)
            + (raw[4] >> 4)   + (raw[5] >> 4)   + (raw[6] >> 4)) & 0x0F;
```
> 实战验证示例：开机 + 制冷(`1`) + 25 ℃(`9`) + 自动风(`0`) + 开屏显 + `YAW1F` → `09 09 60 50 00 20 00 E0`。

---

## 5. 每个代码模块做什么？

| 组件目录 | 核心文件 | 任务 / 同步机制 | 职责一句话总结 |
| --- | --- | --- | --- |
| `main/` | `main.c` | `app_main()` | 按依赖顺序初始化所有组件，并用 3 个回调函数完成模块间解耦胶合 |
| `components/board_config/` | `board_config.h`, `Kconfig` | 编译期配置 | 集中管理微雪开发板所有引脚定义、预留外设和 `menuconfig` 选项 |
| `components/ac_protocol/` | `ac_state.h`, `ac_protocol.c`, `ac_protocol_gree.c` | 纯无状态 C99 | 定义统一状态/命令模型、协议适配器注册表与格力 8 字节编解码器 |
| `components/config_store/` | `config_store.c` | RAM 缓存 + CRC32 | 读写 NVS 中的 Wi-Fi/MQTT 凭据、空调目标状态及 4 个原始学习槽位 |
| `components/state_manager/` | `state_manager.c` | 静态 `s_mutex` | 维护线程安全的全局状态快照，分离目标状态与二期物理观测状态 |
| `components/ir_driver/` | `ir_tx.c`, `ir_rx.c` | TX 互斥锁；RX ISR + 任务 | 基于 ESP-IDF v6 `esp_driver_rmt` 实现 38 kHz 载波发码与 DMA 抓包 |
| `components/wifi_manager/` | `wifi_manager.c` | 系统事件 + `esp_timer` | Wi-Fi STA 联网、2 s→30 s 退避重连与双服务器 SNTP 对时 |
| `components/mqtt_service/` | `mqtt_service.c`, `mqtt_codec.c` | MQTT 任务 + 60 s 心跳 | 订阅 `cmd` 解析校验 JSON，上报 `ack`、`state`(retained)、`availability`、`telemetry` |
| `components/ac_manager/` | `ac_manager.c`, `ac_cmd_validator.c` | `ac_ctrl_task` (prio 6) | 单队列串行处理全部控制命令，执行幂等去重、过期检查、发码与喂狗 |
| `components/lcd_driver/` | `lcd_driver.c` | SPI2 DMA + LEDC | 初始化 ST7789V3 屏幕（反色/偏移）与 GPIO46 5 kHz 背光 PWM |
| `components/ui_manager/` | `ui_manager.c` | LVGL 任务 + 100 ms timer | 渲染 320×172 横屏仪表盘，并预留 `ui_mode_t` 供第三阶段表情动画接入 |
| `components/cli_console/` | `cli_console.c` | `esp_console` 任务 | 原生 USB 交互命令行，完成配网、MQTT 配置、红外学习与台架诊断 |
| `Firmware/host_tests/` | `test_phase1.c` | 宿主机 `gcc` | 免硬件验证格力协议编解码、±100 µs 抖动容差、命令校验与去重 |
| `tools/` | `mqtt_test_cli.py` | Python 3 + `paho-mqtt` | 上位机主题监控、单条命令发送与第一阶段自动化验收脚本 |

---

## 6. 后续二次开发：怎么修改代码？

### 6.1 修改引脚、屏幕方向或默认参数（免改代码）
运行 `cd Firmware && idf.py menuconfig`，进入 **`AI Smart AC Assistant Configuration`** 菜单：
- 修改红外发射/接收 GPIO 及高低电平极性；
- 切换默认格力变体（`YAW1F` / `YBOFB`）；
- 切换横屏 `90 deg` / `270 deg` 方向及默认背光亮度；
- 修改 MQTT 主题前缀、SNTP 服务器与心跳间隔。

### 6.2 给项目新增一个空调品牌（如美的 / 大金）
1. 在 `Firmware/components/ac_protocol/` 新建 `ac_protocol_<brand>.c`，实现 `encode()` 和 `decode()` 并导出 `const ac_protocol_adapter_t g_ac_adapter_<brand>`；
2. 在 `Firmware/components/ac_protocol/ac_protocol.c` 的 `s_adapters[]` 数组中追加 `&g_ac_adapter_<brand>`；
3. 将新 `.c` 文件加入 `Firmware/components/ac_protocol/CMakeLists.txt`；
4. 编译烧录后，在串口输入 `ac protocol <brand>` 即可动态切换并掉电保存。

### 6.3 新增一个空调控制字段（以 `xfan` 干燥防霉为例）
按数据流依次修改 5 处即可端到端生效：
1. `ac_state.h`：在 `ac_state_t` 增加 `bool xfan;`，并更新 `ac_state_equals()`；
2. `ac_command.h`：增加位掩码 `#define AC_FIELD_XFAN (1U << 10)`；
3. `mqtt_codec.c`：在 `mqtt_codec_parse_command()` 中解析 `"xfan"` 布尔键并置位 `AC_FIELD_XFAN`，并在 `mqtt_codec_format_state_json()` 中序列化；
4. `ac_cmd_validator.c`：在 `ac_cmd_validate_and_merge()` 中根据 `AC_FIELD_XFAN` 合并该字段；
5. `ac_protocol_gree.c`：在 `ac_gree_encode_bytes()` 中打包进 `out_raw[2]` 的 `bit[7]`（并在 `ac_gree_decode_bytes()` 中解包）。

### 6.4 接入第二阶段（QMI8658A 传感器）与第三阶段（AI 动画）
- **第二阶段（IMU 物理观测）**：引脚宏（`BOARD_IMU_I2C_SCL_GPIO=47`, `SDA=48`, `ADDR=0x6B`）已在 `board_config.h` 预留。新增 `components/imu_monitor/` 组件完成采样分类后，直接调用 `state_manager_set_observed(AC_OBSERVED_RUNNING, confidence)`，LCD 界面和 MQTT `state` 报文会自动同步更新。
- **第三阶段（LCD 情绪/状态动画）**：`ui_manager.h` 已预留 `ui_mode_t`（`UI_MODE_THINKING` / `UI_MODE_EXECUTING` / `UI_MODE_VERIFYING` / `UI_MODE_SUCCESS` 等），在 `ui_manager.c` 的 `render_snapshot()` 中按 `mode` 切换对应 LVGL 动画页面即可。

### 6.5 本地修改后如何快速验证？
1. **先跑宿主机单元测试（2 秒验证协议与核心逻辑）**：
   ```bash
   gcc -std=c99 -Wall -Wextra -Werror -pedantic -Wshadow -O2 -DAC_HOST_TEST=1 \
       -IFirmware/host_tests/mocks \
       -IFirmware/components/ac_protocol/include \
       -IFirmware/components/ac_manager/include \
       Firmware/components/ac_protocol/ac_protocol.c \
       Firmware/components/ac_protocol/ac_protocol_gree.c \
       Firmware/components/ac_manager/ac_cmd_validator.c \
       Firmware/host_tests/test_phase1.c \
       -o /tmp/test_phase1 && /tmp/test_phase1 && rm -f /tmp/test_phase1
   ```
2. **再执行 ESP-IDF v6.1.1 交叉编译与烧录**：
   ```bash
   cd Firmware
   idf.py build
   idf.py flash monitor
   ```
