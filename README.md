# FFplay-QT

基于 **FFmpeg** + **SDL2** + **Qt5** + **GStreamer WebRTC** 的多功能媒体播放器。

支持本地文件、常见网络流协议以及 **WHEP/WHIP WebRTC** 协议。

---

## 功能

- 本地媒体文件播放（mp4、mkv、avi、mov 等）
- 网络流播放：RTMP、RTSP、HLS、HTTP
- **WHEP 接收**：播放远端 WebRTC 流
- **WHIP 推流**：本地摄像头推送到 WebRTC 服务器
- 倍速播放（0.5x ~ 3.0x）、暂停、进度拖拽

---

## 依赖

```bash
# Ubuntu / Debian
sudo apt install build-essential cmake pkg-config
sudo apt install qtbase5-dev libavformat-dev libavcodec-dev libavutil-dev \
                 libswscale-dev libswresample-dev libsdl2-dev
sudo apt install libgstreamer-plugins-bad1.0-dev libgstreamer-plugins-base1.0-dev \
                 libgstreamer1.0-dev libsoup2.4-dev libjson-glib-dev
```

## 编译

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

## 运行

```bash
# 本地文件
./build/ffplay-qt test.mp4

# 网络流
./build/ffplay-qt rtmp://ns8.indexforce.com/home/mystream
./build/ffplay-qt rtmp://liteavapp.qcloud.com/live/liteavdemoplayerstreamid

# WHEP 接收 (播放 WebRTC 流)
./build/ffplay-qt whep://localhost:8888/whep

# WHIP 推流 (摄像头推送到 WebRTC)
./build/ffplay-qt "whip://localhost:8888/whip?source=camera"

# WHIP 指定摄像头设备
./build/ffplay-qt "whip://localhost:8888/whip?source=camera:/dev/video1"
```

### 测试服务器

```bash
./scripts/whep_test_server.py
```

默认监听 `0.0.0.0:8888`，同时提供 WHIP（推流）和 WHEP（播放）端点。

---

## 操作

| 操作 | 方式 |
|------|------|
| 暂停/继续 | 点击 ▶ / ⏸ 按钮 |
| 进度拖拽 | 拖动进度条 |
| 倍速切换 | 点击速度按钮循环切换 |
| 打开文件 | File → Open... (Ctrl+O) |
| 打开 URL | 地址栏输入后回车 (Ctrl+N) |

---

## 项目结构

```
├── CMakeLists.txt          # CMake 构建配置
├── README.md
├── .gitignore
├── test.mp4                # 测试媒体文件
├── scripts/
│   └── whep_test_server.py # WHEP/WHIP 测试服务器
└── src/
    ├── main.cpp            # 入口 + 信号/槽连接 + WHIP 模式
    ├── play/
    │   ├── player.h        # SharedState / PacketQueue / VideoPlayer
    │   └── player.cpp      # FFmpeg 解复用/解码 + SDL 音频 + WebRTC 桥接
    ├── ui/
    │   ├── ui.h            # VideoWidget / MainWindow
    │   └── ui.cpp          # UI 布局与绘制
    └── webrtc/
        ├── webrtc_session.h/cpp  # WHEP 接收端 (WebRTC → 解码 → QImage)
        └── whip_session.h/cpp    # WHIP 推流端 (摄像头 → VP8 → WebRTC)
```

### 模块说明

| 模块 | 路径 | 职责 |
|------|------|------|
| **play** | `src/play/` | 核心播放引擎：FFmpeg 解复用/解码、SDL 音频输出、A-V 同步、WebRTC 帧桥接 |
| **ui** | `src/ui/` | Qt 界面：VideoWidget 渲染、MainWindow 控件、播放控制交互 |
| **webrtc** | `src/webrtc/` | WebRTC 信令与媒体管道：WHEP 接收、WHIP 推流、GStreamer webrtcbin 集成 |

---

## 架构

```
WHIP 推流:
  Camera → v4l2src → tee ─┬→ queue → vp8enc → webrtcbin → WHIP server
                           └→ queue → videoconvert → appsink (本地预览)

WHEP 接收:
  WHIP server → webrtcbin → rtpdepay → decode → videoconvert → appsink → QImage
```

### 关键设计

- **预览优先**：WHIP 推流时，tee 预览分支优先于网络分支，网络反压时预览不受影响
- **网络隔离**：网络队列启用 `leaky=2`，网络拥塞时丢弃旧帧而非阻塞上游
- **帧率控制**：WebRTC 接收路径根据帧间隔限速，避免瞬时帧爆发导致 UI 卡顿
- **零拷贝渲染**：appsink 输出 RGB 直接映射为 QImage，仅一次深拷贝

---

## License

MIT
# FFmpeg-Qt
