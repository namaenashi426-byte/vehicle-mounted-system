# 基于 i.MX6ULL 的车载信息终端

在 100ask i.MX6ULL Pro 开发板上实现的个人学习项目，使用 C 和 Qt Widgets 开发，包含车辆仪表、GPS 定位与行程记录、本地音乐和视频播放、亮度与音量设置。车辆数据目前使用模拟数据，尚未接入真实 CAN 总线。

日常运行和继续开发使用 `master`。两个测试分支用于排查 **Media 模块中，全屏视频的双指操作被误判为滑动** 的问题，说明见下文。

## 本分支测试：Media 全屏视频删除松手时的横滑判断

**调试位置：Media → Video → 全屏播放画面。** 为避免双指点击被误当成快进或回退，这版尝试只认移动过程中已经发生的横滑，松手时不再根据起终点位置另外判断横滑。

实际改动：

- 移动时已认出横滑：松手后仍然跳转。
- 移动时没认出横滑：松手时不再另外判断横滑。
- 多指处理也改了：仅移动时检查当前是否多指，按下和松手照常处理。
- 松手时判断上下滑动、调节音量和亮度的代码仍然保留。

**实测失败：连续快速双指点击，仍会误快进或回退，还会误调音量、亮度。** 日志中误跳转前已经出现横滑预览，说明并非来自已删除的松手横滑判断；具体漏拦时序尚未定位。

测试后已恢复原程序，本分支保留失败版本供回顾。它包含多处改动，不能当成“旧版只删一个判断”的实验。测试代码版本为 [a50830d](https://github.com/namaenashi426-byte/vehicle-mounted-system/commit/a50830dd33598c6eb649daf91caaf3a787ac71f1)；正常使用和继续开发请回到 [master](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/master)。

## 当前功能与进展

以下按截至 2026-12-04 的主线代码和已有调试记录整理，分别列出已经实现的功能和仍待验证的部分。

| 模块 | 已实现的功能 | 当前限制与待验证项 |
| --- | --- | --- |
| Dashboard 仪表 | 速度、转速、水温、油量；超速、高水温、低油量、高转速告警；GPS 状态和媒体快捷控制 | 车辆数据来自 mock；环境温度没有传感器，显示占位值 |
| GPS 定位 | 串口接收 NMEA，解析 GGA/RMC，显示经纬度、卫星数、定位状态和速度；定位超时失效 | 已有主机报文回放验证，仍缺真实有效定位的完整实测；串口固定为 `/dev/ttymxc5`、9600 波特率 |
| Trip 行程 | 有效定位点写入 CSV；重启续写、新建行程、历史列表、无底图轨迹预览、回放和 GPX 导出 | 尚未用真实行程和第三方软件完整验证；没有底图，也没有文件容量管理 |
| Media 音乐 | 扫描 WAV；播放、暂停、重播、上一首/下一首；单曲循环、列表循环、顺序播放；进度拖动；离开页面继续播放 | 已验证自动续播、暂停和恢复，连续切歌及长时间稳定性仍需回归 |
| Media 视频 | 扫描 MP4；全屏播放、暂停、上一部/下一部、进度条、文件名和时间显示；单击控制条、双击暂停/继续、左右滑动跳进度、上下滑动调亮度/音量 | 已排查繁忙拒帧和多指误滑问题；不同视频尺寸、帧率的流畅度仍受板子性能限制，尚无完整性能表 |
| Settings 设置 | 亮度、速度单位、音量；亮度和音量拖动时实时生效、松手保存；启动加载配置 | 亮度 0% 表示最暗，保留背光；单位只改变速度显示，距离仍为 km；保存失败及重启保持需继续实机回归 |
| 系统与配置 | 单实例锁、运行日志、启停脚本；配置临时文件替换并同步；正常退出保存配置、关闭媒体和 GPS | 尚未完成日志轮转、开机自启及长时间运行验收 |

下一阶段计划是网络模块；GPS 真实行程验证、Media 性能统计和现有功能回归另行补齐。倒车影像、真实 CAN 和地图底图尚未实现。

## Media 全屏视频手势测试分支

这两次实验调试的是 **Media 模块的全屏视频手势**。原问题是：两根手指先后按下，即使没有实际滑动，也可能被当成左右滑动，导致视频误快进或回退。

| 分支 | 改了什么、想验证什么 | 实测结果 |
| --- | --- | --- |
| [`master`](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/master) | 一次操作只要出现过多指，就记住并忽略这次操作后续的画布手势；下一次新的单指按下才恢复 | 用户已确认此前复现的双指误跳进度不再发生；当前继续开发的版本 |
| [视频手势：关闭多指忽略](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-touch-without-multi-ignore) | 暂时关闭多指忽略，观察第二指按下和松手时，究竟是在预览进度还是实际跳转 | 第二指按下只显示目标时间；松手才真正跳转，整个过程只跳一次。按住较久时，视频仍在播放，松手重新算出的目标可能比最初预览靠后 |
| [视频手势：删除松手时的横滑判断](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-move-only-seek) | 移动时已经认出的横滑仍在松手后跳转；移动时没有认出横滑，松手时不再根据位移另外判断，尝试避免双指误跳 | **失败**：连续快速双指点击仍会误快进或回退，还会误调音量、亮度。测试后已恢复原程序，分支只供回顾 |

第二个测试版还改了多指处理：只在移动时检查当前是否多指，按下和松手照常处理；松手时判断上下滑动的代码仍然保留。因此它包含多处改动，不能把失败结果简单归为“只删一个横滑判断也没用”。各测试分支顶部有对应的操作和结果说明。

## 目标平台与依赖

- 开发板：100ask i.MX6ULL Pro，7 寸 1024×600 屏幕，GT911 触摸，WM8960 音频。
- 板端系统：Buildroot 2020.02、Linux 4.9.88、ARMv7。
- 界面：Qt 5.12.8 Widgets，使用 `linuxfb` 显示、`tslib` 接收触摸输入。
- 媒体：Qt Multimedia 和板端 GStreamer 后端；运行环境需包含相应的解封装、解码及 ALSA 输出插件。仓库不附带这些系统库和插件。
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

音量通过 ALSA mixer 联动耳机和扬声器控件；这与播放文件的媒体后端是两部分逻辑。当前程序已经移除 `QProcess/aplay` 播放路径，不再创建 aplay 子进程。

视频使用自定义画布替代旧的 `QVideoWidget` 路径。画布保存最新图像供重绘，视频接收接口不再因为重绘繁忙而返回失败；这解决了此前的繁忙拒帧报错，但不保证高分辨率视频能流畅播放。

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

学习笔记、Debug 记录和工作过程材料保存在本地工作区，按 `.gitignore` 排除，不随源码仓库发布。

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

当前顶层 CMake 会查找 Qt5 Widgets、Qt5 Multimedia、ALSA 和线程库；即使只想构建命令行目标，配置阶段也仍需这些依赖。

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

已有配置时保留原文件，以免覆盖保存的音量、亮度和单位。音乐和视频另行放入 `/opt/vehicle/media/`；程序当前分别按 `*.wav` 和 `*.mp4` 扫描，实际能否播放还取决于板端解码插件。

**更新已有程序时，先停止旧程序，再替换可执行文件：**

```bash
adb shell /opt/vehicle/stop.sh
adb push build-arm/vehicle_ui /opt/vehicle/bin/vehicle_ui
adb shell 'chmod 755 /opt/vehicle/bin/vehicle_ui'
```

脚本首次部署后可以继续使用；后续修改过 `deploy/run.sh` 或 `deploy/stop.sh` 时，再同步对应脚本。C/C++ 源码不需要复制到板子上。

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

音量百分比写入 mixer 前经过曲线映射，界面仍显示百分比。保存配置采用同目录临时文件替换，并同步文件及目录；这不等于已经完成真实掉电验证。

## 主机测试的当前状态

`tests/` 保留 NMEA、行程记录、配置、GPS 服务、音量控制和应用启动六类测试源码，详见 [测试说明](tests/README.md)。这些测试覆盖解析、持久化和错误处理，不能代替屏幕触摸、扬声器听感或真实 GPS 验证。

**当前顶层 CMake 没有接入 `tests/`，也没有实现 `VEHICLE_BUILD_UI`、`VEHICLE_BUILD_TESTS` 等旧选项。** 旧版 README 中“关闭 UI 后直接运行整套主机测试”的命令已不适用于当前版本，故不再列为可用步骤。恢复统一测试入口是后续维护项。
