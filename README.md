# 基于 i.MX6ULL 的车载信息终端

在 100ask i.MX6ULL Pro 开发板上实现的个人学习项目，使用 C 和 Qt Widgets 开发，包含车辆仪表、GPS 定位与行程记录、本地音乐和视频播放、亮度与音量设置。车辆数据目前使用模拟数据，真实 CAN 接入列入后续计划。

日常运行和继续开发使用 `master`。两个测试分支用于排查 **Media 模块中，全屏视频的双指操作被误判为滑动** 的问题，说明见下文。

## 本分支测试：Media 全屏视频删除松手时的横滑判断

**调试位置：Media → Video → 全屏播放画面。** 本分支尝试让松手跳转只使用移动过程中已识别的横滑，解决双指点击误快进或回退的问题。

实际改动：

- 松手时，仅执行移动过程中已经识别的横滑跳转。
- 移动时，检查当前是否多指并过滤对应输入。
- 按下和松手事件照常处理。
- 松手时保留上下滑动判断，以及对应的音量、亮度调节。

**实测失败：连续快速双指点击，仍会误快进或回退，还会误调音量、亮度。** 测试后已恢复原程序。

本分支保留失败版本供回顾，测试代码版本为 [a50830d](https://github.com/namaenashi426-byte/vehicle-mounted-system/commit/a50830dd33598c6eb649daf91caaf3a787ac71f1)。日常运行和继续开发使用 [master](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/master)。

## 当前功能与进展

更新日期：2026-12-04。

| 模块 | 已实现的功能 | 当前状态与后续工作 |
| --- | --- | --- |
| Dashboard 仪表 | 速度、转速、水温、油量；超速、高水温、低油量、高转速告警；GPS 状态和媒体快捷控制 | 车辆数据来自 mock；环境温度显示 `--` |
| GPS 定位 | 串口接收 NMEA，解析 GGA/RMC，显示经纬度、卫星数、定位状态和速度；定位超时失效 | 主机报文回放已验证，真实定位实测待补；串口固定为 `/dev/ttymxc5`、9600 波特率 |
| Trip 行程 | 有效定位点写入 CSV；重启续写、新建行程、历史列表、无底图轨迹预览、回放和 GPX 导出 | 真实行程、第三方 GPX 兼容性待验证；底图和文件容量管理待实现 |
| Media 音乐 | 扫描 WAV；播放、暂停、重播、上一首/下一首；单曲循环、列表循环、顺序播放；进度拖动；离开页面继续播放 | 自动续播、暂停和恢复已验证；连续切歌及长时间稳定性待回归 |
| Media 视频 | 扫描 MP4；全屏播放、暂停、上一部/下一部、进度条、文件名和时间显示；单击控制条、双击暂停/继续、左右滑动跳进度、上下滑动调亮度/音量 | 已处理繁忙拒帧和多指误滑问题；不同尺寸、帧率的视频性能统计待补 |
| Settings 设置 | 亮度、速度单位、音量；亮度和音量拖动时实时生效、松手保存；启动加载配置 | 亮度 0% 为最暗并保留背光；速度单位可选 km/h、mph，距离固定 km；保存失败及重启保持待回归 |
| 系统与配置 | 单实例锁、运行日志、启停脚本；配置临时文件替换并同步；正常退出保存配置、关闭媒体和 GPS | 日志轮转、开机自启及长时间运行验收待完成 |

下一阶段计划是网络模块；GPS 真实行程验证、Media 性能统计和现有功能回归另行补齐。后续功能包括倒车影像、真实 CAN 和地图底图。

## Media 全屏视频手势测试分支

这两次实验调试的是 **Media 模块的全屏视频手势**。原问题是：两根手指先后按下并保持静止，画面会将两指间的位置变化识别为左右滑动，导致视频误快进或回退。

| 分支 | 改了什么、想验证什么 | 实测结果 |
| --- | --- | --- |
| [`master`](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/master) | 一次操作只要出现过多指，就记住并忽略这次操作后续的画布手势；下一次新的单指按下才恢复 | 已通过此前双指误跳进度场景的复测；当前继续开发的版本 |
| [视频手势：关闭多指忽略](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-touch-without-multi-ignore) | 暂时关闭多指忽略，观察第二指按下和松手时，究竟是在预览进度还是实际跳转 | 第二指按下只显示目标时间；松手才真正跳转，整个过程只跳一次。按住较久时，视频仍在播放，松手重新算出的目标可能比最初预览靠后 |
| [视频手势：删除松手时的横滑判断](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-move-only-seek) | 松手时仅执行移动过程中已识别的横滑，尝试避免双指误跳 | **失败**：连续快速双指点击仍会误快进或回退，还会误调音量、亮度。测试后已恢复原程序，分支保留用于回顾 |

第二个测试版还调整了多指处理：仅在移动时检查当前是否多指，按下和松手照常处理；松手时保留上下滑动判断。各测试分支顶部记录了完整改动和实测结果。

## 目标平台与依赖

- 开发板：100ask i.MX6ULL Pro，7 寸 1024×600 屏幕，GT911 触摸，WM8960 音频。
- 板端系统：Buildroot 2020.02、Linux 4.9.88、ARMv7。
- 界面：Qt 5.12.8 Widgets，使用 `linuxfb` 显示、`tslib` 接收触摸输入。
- 媒体：Qt Multimedia 和板端 GStreamer 后端；系统库及相应的解封装、解码、ALSA 输出插件由板端运行环境提供。
- 构建环境：WSL/Linux、CMake 3.16 或更新版本、ARM GCC 7.5.0，以及与板端匹配的 Qt/ALSA sysroot。

## 程序结构

```text
Qt Widgets 界面：Dashboard / Media / Trip / Settings
    ├── C 应用核心：配置、车辆状态、告警、GPS 数据
    │     ├── GPS 服务：串口线程 → NMEA 解析 → 队列 → 主线程
    │     ├── 行程服务：定位筛选 → CSV / 距离统计 / GPX
    │     └── 车辆 HAL：当前使用 mock 数据
    └── 媒体：一个 QMediaPlayer 统一播放音乐和视频
          ├── 音频经 GStreamer 输出到 ALSA
          └── 视频经 DropVideoSurface → QImage → VideoCanvas 绘制
```

音频和视频共用一个 QMediaPlayer；耳机和扬声器的音量通过 ALSA mixer 联动调节。

视频使用自定义画布接收和绘制图像，画布保存最新帧供重绘。当前绘制方式已解决此前的繁忙拒帧报错。

## 目录说明

```text
src/
├── main.c                     命令行演示入口，打印 10 次状态后退出
├── app/                       初始化、状态汇总、告警、GPS 新鲜度
├── hal/                       车辆数据接口与 mock 实现
├── services/
│   ├── gps_service.* / gps_queue.*  GPS 串口线程与队列
│   ├── nmea.*                 GGA / RMC 解析
│   ├── trip_recorder.*        行程 CSV、统计、轨迹读取与 GPX 导出
│   ├── audio_mixer.*          ALSA 音量控制
│   └── settings.* / log.* / vehicle_warnings.*
└── ui/main.cpp                Qt 页面、媒体会话、视频画布和手势

configs/settings.conf          首次部署可用的配置示例
deploy/                        板端目录说明、run.sh / stop.sh
tests/                         六类主机测试源码及说明
tools/tslib_touch_probe.c       触摸输入排查工具
CMakeLists.txt                 应用构建入口
arm-100ask_imx6ull-toolchain.cmake  交叉工具链配置
```

学习笔记、Debug 记录和工作过程材料保存在本地工作区，由 `.gitignore` 管理排除项。

## 交叉编译

在 WSL/Linux 的项目根目录执行。先检查 `arm-100ask_imx6ull-toolchain.cmake` 中的 `TOOLCHAIN_ROOT`，把它改成当前主机的 SDK 路径；文件内现有路径是本项目开发机的路径。

```bash
cmake -S . -B build-arm \
  -DCMAKE_TOOLCHAIN_FILE=arm-100ask_imx6ull-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-arm -j"$(nproc)"
```

构建生成：

- `build-arm/vehicle_ui`：完整图形程序，日常部署使用它。
- `build-arm/vehicle_app`：C 命令行演示，供观察核心状态和数据。

当前顶层 CMake 为两个应用目标统一查找 Qt5 Widgets、Qt5 Multimedia、ALSA 和线程库。

## 部署到开发板

板端目录约定：

```text
/opt/vehicle/
├── bin/vehicle_ui
├── config/settings.conf
├── media/                     WAV 音乐和 MP4 视频
├── data/
│   ├── trips/                 行程 CSV
│   └── exports/               导出的 GPX
├── logs/vehicle.log
├── run/vehicle_ui.lock         运行时单实例锁
├── run.sh
└── stop.sh
```

首次部署先创建目录，再复制程序和脚本。以下 `adb` 命令在开发主机执行：

```bash
adb shell 'mkdir -p /opt/vehicle/bin /opt/vehicle/config /opt/vehicle/media /opt/vehicle/logs /opt/vehicle/run /opt/vehicle/data/trips /opt/vehicle/data/exports'
adb push build-arm/vehicle_ui /opt/vehicle/bin/vehicle_ui
adb push deploy/run.sh /opt/vehicle/run.sh
adb push deploy/stop.sh /opt/vehicle/stop.sh
adb shell 'chmod 755 /opt/vehicle/bin/vehicle_ui /opt/vehicle/run.sh /opt/vehicle/stop.sh'
```

首次安装可以复制配置示例：

```bash
adb push configs/settings.conf /opt/vehicle/config/settings.conf
```

更新时保留已有配置。音乐和视频放入 `/opt/vehicle/media/`；程序分别按 `*.wav` 和 `*.mp4` 扫描，播放格式由板端解码插件支持。

**更新已有程序时，先停止旧程序，再替换可执行文件：**

```bash
adb shell /opt/vehicle/stop.sh
adb push build-arm/vehicle_ui /opt/vehicle/bin/vehicle_ui
adb shell 'chmod 755 /opt/vehicle/bin/vehicle_ui'
```

脚本首次部署后可以继续使用；后续修改过 `deploy/run.sh` 或 `deploy/stop.sh` 时，再同步对应脚本。板端运行程序、脚本、配置和媒体文件，C/C++ 源码保留在开发主机。

## 启动、停止和查看日志

进入板端终端：

```bash
adb shell
/opt/vehicle/run.sh
```

`run.sh` 设置 `linuxfb`、`tslib:/dev/input/event1` 和日志路径，然后以前台方式运行程序。此时可以在该终端用 **Ctrl+C** 正常退出。需要从另一个终端停止时，在开发主机执行：

```bash
adb shell /opt/vehicle/stop.sh
```

程序收到 SIGINT/SIGTERM 后，先记录退出请求，由 Qt 主线程关闭媒体、行程记录，再保存配置并停止 GPS。`stop.sh` 先发 SIGTERM，最多等待约 5 秒，仍未退出才发 SIGKILL。单实例锁用于避免多个 UI 同时占用设备。

查看最近日志：

```bash
adb shell tail -n 60 /opt/vehicle/logs/vehicle.log
```

## 配置

配置位于 `/opt/vehicle/config/settings.conf`，示例值见 [configs/settings.conf](configs/settings.conf)。

| 配置键 | 用途 |
| --- | --- |
| `volume_playback` | 数字播放增益，0～100 |
| `volume_headphone` / `volume_speaker` | 耳机和扬声器音量，界面联动调节；加载旧配置时，两路取较小值统一 |
| `brightness` | 界面亮度位置，0～100；映射到实际背光刻度时保留最小亮度 |
| `units_speed` | 速度单位：1 为 km/h，0 为 mph |

音量百分比写入 mixer 前经过曲线映射，界面显示百分比。保存配置采用同目录临时文件替换，并同步文件及目录。

## 主机测试的当前状态

`tests/` 包含 NMEA、行程记录、配置、GPS 服务、音量控制和应用启动六类测试源码，覆盖解析、持久化和错误处理。详见 [测试说明](tests/README.md)。

当前顶层 CMake 构建应用程序，`tests/` 接入和统一主机测试命令待恢复。
