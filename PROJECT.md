# ESP32-S3 WiFi 摄像头图传系统

## 项目概述

基于 ESP32-S3 + OV5640 的 WiFi 实时图传系统。摄像头采集 JPEG 图像，通过 HTTP MJPEG 流推送到手机浏览器，支持实时查看、全屏、分辨率切换。

### 硬件平台

| 组件 | 型号 |
|------|------|
| MCU | ESP32-S3 (N16R8, 16MB Flash / 8MB PSRAM) |
| 开发板 | ESP32-S3-DevKitC-1 |
| 摄像头 | OV5640 (500万像素) |

---

## 系统架构

```
┌─────────────────────────────────────────────────┐
│                   ESP32-S3                       │
│                                                  │
│  ┌──────────┐  ┌──────────┐  ┌───────────────┐  │
│  │ OV5640   │  │ FreeRTOS │  │ WiFi STA      │  │
│  │ Camera   │  │ Tasks    │  │ (esp_wifi)    │  │
│  │ JPEG Out │  │          │  │               │  │
│  └────┬─────┘  └────┬─────┘  └───────┬───────┘  │
│       │              │               │           │
│       ▼              ▼               │           │
│  ┌──────────┐  ┌──────────┐          │           │
│  │ Frame    │  │ HTTP     │◄─────────┘           │
│  │ Buffer   │──▶│ Server   │                      │
│  │ Queue    │  │ MJPEG    │                      │
│  └──────────┘  │ Stream   │                      │
│                └────┬─────┘                      │
│                     │                             │
│                ┌────┴─────┐                      │
│                │ mDNS     │                      │
│                │ esp32     │                      │
│                │ camera    │                      │
│                │ .local    │                      │
│                └──────────┘                      │
└─────────────────────┬───────────────────────────┘
                      │ HTTP :80
                      ▼
             ┌────────────────┐
             │   手机浏览器    │
             │  HTML5 MJPEG   │
             │  实时画面查看   │
             └────────────────┘
```

### 数据流

```
OV5640 → esp_camera_fb_get() → Frame Buffer Queue
                                    │
                           FreeRTOS Queue (x3)
                                    │
                          ┌─────────┴─────────┐
                          ▼                   ▼
                    HTTP /stream        (多客户端共享
                  MJPEG multipart        同一队列)
```

---

## 文件结构

```
esp32s3wificamera/
├── CMakeLists.txt             # 项目根，定义项目名
├── sdkconfig.defaults         # 默认 Kconfig 配置
├── partitions.csv             # Flash 分区表 (4MB factory)
├── PROJECT.md                 # 本文档
└── main/
    ├── CMakeLists.txt          # 组件编译脚本
    ├── idf_component.yml       # 依赖声明
    ├── Kconfig.projbuild       # WiFi 配置菜单
    ├── camera_pinout.h         # OV5640 引脚定义
    └── main.c                  # 主程序 (纯C)
```

---

## 依赖组件

| 组件 | 版本 | 用途 |
|------|------|------|
| `espressif/esp32-camera` | ^2.1.7 | OV5640 驱动，JPEG 采集 |
| `espressif/mdns` | ^1.11.1 | mDNS 域名广播 (`esp32camera.local`) |

> WiFi 使用 ESP-IDF 内置的 `esp_wifi` C API，无需额外组件。

---

## 核心模块详解

### 1. 摄像头模块

```c
camera_config_t {
    .pixel_format  = PIXFORMAT_JPEG,    // OV5640 硬件 JPEG 编码
    .frame_size    = FRAMESIZE_SVGA,    // 800×600
    .jpeg_quality  = 12,               // 0-63，越小质量越高
    .fb_count      = 3,                // 3个帧缓冲
    .fb_location   = CAMERA_FB_IN_PSRAM, // 使用 PSRAM
    .xclk_freq_hz  = 20000000,         // 20MHz XCLK
}
```

OV5640 支持硬件 JPEG 输出，无需软件编码，大幅降低 CPU 负载。

### 2. 帧缓冲队列

```
采集任务 (capture, core 0)
    │
    ▼
esp_camera_fb_get() → Frame Buffer
    │
    ▼
xQueueSend(fb_queue) ──→ ┌──────────┐
                          │ Queue x3 │ ← xQueueReceive (HTTP handler)
                          │ (指针)   │
                          └──────────┘
```

- 队列深度 3，平衡延迟与吞吐
- 队列满时丢弃最旧帧（非阻塞发送），保证实时性
- 采集任务延迟 10ms，约 30-50 FPS

### 3. HTTP 服务器

| 端点 | 方法 | 功能 |
|------|------|------|
| `/` | GET | HTML5 前端页面 |
| `/stream` | GET | MJPEG 实时流 (multipart/x-mixed-replace) |
| `/control?resolution=X` | GET | 分辨率切换 (QVGA\|VGA\|SVGA\|XGA) |
| `/status` | GET | JSON 状态 (IP, SSID, 运行时间) |

MJPEG 流格式：
```
--frame
Content-Type: image/jpeg
Content-Length: <字节数>

<JPEG 二进制数据>

--frame
...
```

### 4. WiFi 连接

- 模式：STA (Station，连接路由器)
- 事件驱动：注册 `WIFI_EVENT` + `IP_EVENT` 回调
- 自动重连：最多重试 `CONFIG_WIFI_MAXIMUM_RETRY` 次
- SSID/密码通过 `idf.py menuconfig` → "WiFi Camera Configuration" 配置

### 5. mDNS 服务

连接 WiFi 后自动注册 mDNS 服务：
- 主机名：`esp32camera`
- 服务类型：`_http._tcp`，端口 80
- 访问方式：`http://esp32camera.local`

---

## 前端页面

嵌入式单页 HTML5，特点：

- 📱 响应式设计，适配手机屏幕
- 🖼️ `<img>` 标签直连 `/stream` MJPEG 流
- 🔄 刷新按钮重建流连接
- 📺 全屏按钮
- 🎚️ 分辨率切换按钮（通过 Ajax 调用 `/control` API）
- 🔁 流断开自动重连（2 秒间隔）

---

## 引脚映射

| OV5640 引脚 | ESP32-S3 GPIO |
|-------------|---------------|
| XCLK | 15 |
| SDA (SCCB) | 4 |
| SCL (SCCB) | 5 |
| D0 (Y2) | 11 |
| D1 (Y3) | 9 |
| D2 (Y4) | 8 |
| D3 (Y5) | 10 |
| D4 (Y6) | 12 |
| D5 (Y7) | 18 |
| D6 (Y8) | 17 |
| D7 (Y9) | 16 |
| VSYNC | 6 |
| HREF | 7 |
| PCLK | 13 |
| PWDN | -1 (软件复位) |
| RESET | -1 (软件复位) |

---

## 编译与烧录

### 前提条件

- ESP-IDF v5.4.4 或更高版本
- Python 3.8+
- **项目路径不能含中文**（ESP-IDF 工具链限制）

### 步骤

```powershell
# 1. 设置目标芯片
idf.py set-target esp32s3

# 2. 配置 WiFi (设置 SSID 和密码)
idf.py menuconfig
# 进入 "WiFi Camera Configuration" 菜单

# 3. 编译
idf.py build

# 4. 烧录并查看日志
idf.py -p COMx flash monitor
```

### 串口输出示例

```
I (1234) wifi_camera: ======================================
I (1234) wifi_camera:   ESP32-S3 WiFi Camera System
I (1234) wifi_camera:   Chip: ESP32-S3, Sensor: OV5640
I (1234) wifi_camera:   Resolution: 800x600 (SVGA)
I (1234) wifi_camera: ======================================
I (1456) wifi_camera: Camera initialized
I (1678) wifi_camera: WiFi connected, IP: 192.168.1.100
I (1678) wifi_camera: mDNS started: http://esp32camera.local
I (1890) wifi_camera: ======================================
I (1890) wifi_camera:   System Ready!
I (1890) wifi_camera:   Open in browser: http://192.168.1.100
I (1890) wifi_camera:   or: http://esp32camera.local
I (1890) wifi_camera: ======================================
```

---

## 设计决策

| 决策 | 理由 |
|------|------|
| 纯 C 实现 | 避免 C++ 编译复杂度，ESP-IDF 原生 API 均为 C |
| 硬件 JPEG 编码 | OV5640 内置 JPEG 编码器，零 CPU 开销 |
| 帧缓冲队列 | 解耦采集与传输，支持多客户端 |
| HTTP + MJPEG | 通用性强，浏览器原生支持 `<img>` 加载 |
| 嵌入式 HTML | 无需 SD 卡/SPIFFS，单文件部署 |
| mDNS | 用户无需记 IP，手机浏览器直接输入域名 |
| STA 模式 | 连接现有路由器，手机同网段即可访问 |

---

## 性能参数

| 参数 | 值 |
|------|-----|
| 分辨率 | 800×600 (SVGA) 默认 |
| 帧率 | ~15-25 FPS (取决于 WiFi 信号) |
| JPEG 质量 | 12/63 (高质量) |
| 单帧大小 | ~20-50 KB (取决于画面复杂度) |
| HTTP 并发 | 建议 1-2 个客户端 |
| 内存占用 | ~200KB PSRAM (3帧缓冲 + 队列) |
| Flash 占用 | < 2MB |