# i.MX6ULL Vehicle-Mounted System

基于 i.MX6ULL 的车载信息终端原型。项目包含 C 应用核心、GPS/NMEA 服务、ALSA 音频控制、Qt Widgets 界面和主机回归测试。

## 触摸测试分支

正常使用和继续开发选 `master`。下面两个版本保留了当时的测试代码，点击名称即可查看。

| 测试版 | 当时想验证什么 | 实际结果 |
| --- | --- | --- |
| [关闭多指忽略](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-touch-without-multi-ignore) | 两指先后按下、再松开，会不会让视频跳转两次？ | 测试中只跳一次：第二指按下时只显示目标时间，松手后才真正跳转。 |
| [松手不再判断横滑](https://github.com/namaenashi426-byte/vehicle-mounted-system/tree/codex/test-move-only-seek) | 去掉松手时重新判断横滑的代码，能否避免双指误快进或回退？ | 失败：快速双指点击仍会误快进或回退，还会误调音量和亮度。 |

第二个版本还改了按下和松手时的多指处理，并保留了松手时判断上下滑动的代码。各版本具体改动写在对应分支的 README 顶部。

## 目标平台

- 开发板：100ask i.MX6ULL，7 寸 1024×600 屏幕，GT911 触摸，WM8960 音频
- 系统：Buildroot 2020.02，Linux 4.9.88，ARMv7
- 板端 Qt：Qt 5.12.8 Widgets，linuxfb + tslib
- 开发主机：WSL/Linux，ARM GCC 7.5.0 交叉工具链，Qt/ALSA sysroot

## 源码结构

```text
src/
├── main.c                 C 命令行入口
├── app/                   应用初始化、状态、告警、GPS 新鲜度
├── hal/                   车辆数据 HAL 与 mock
├── services/              GPS、NMEA、settings、日志、音频策略/混音器
└── ui/main.cpp            Qt Widgets 界面与 QProcess/aplay 接入

tests/                     主机回归测试，不依赖板端 Qt/ALSA
deploy/                    板端 run.sh / stop.sh / 目录说明
configs/settings.conf      默认配置
CMakeLists.txt             交叉构建入口
arm-100ask_imx6ull-toolchain.cmake
```

## 板端构建

在项目根目录执行：

```bash
cmake -S . -B build-arm \
  -DCMAKE_TOOLCHAIN_FILE=arm-100ask_imx6ull-toolchain.cmake
cmake --build build-arm -j"$(nproc)"
```

构建产物：

```text
build-arm/vehicle_app
build-arm/vehicle_ui
```

`vehicle_ui` 需要 sysroot 中的 Qt5 Widgets、ALSA 和 pthread；`vehicle_app` 只依赖 C 核心。

## 主机回归测试

```bash
cmake -S . -B /tmp/vehicle-host-tests \
  -DVEHICLE_BUILD_UI=OFF \
  -DVEHICLE_BUILD_TESTS=ON \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/vehicle-host-tests --parallel 4
ctest --test-dir /tmp/vehicle-host-tests --output-on-failure -V
```

主机测试不需要 Qt/ALSA 开发包，也不会读写板端 `/opt/vehicle`。

## 板端部署

统一目录：

```text
/opt/vehicle/
├── bin/vehicle_ui
├── config/settings.conf
├── media/*.wav
├── logs/vehicle.log
├── run/vehicle_ui.lock
├── run.sh
└── stop.sh
```

部署 `vehicle_ui` 和脚本：

```bash
adb push build-arm/vehicle_ui /opt/vehicle/bin/vehicle_ui
adb push deploy/run.sh /opt/vehicle/run.sh
adb push deploy/stop.sh /opt/vehicle/stop.sh
adb shell 'chmod 755 /opt/vehicle/bin/vehicle_ui /opt/vehicle/run.sh /opt/vehicle/stop.sh'
```

启动：

```bash
/opt/vehicle/run.sh
```

停止：

```bash
/opt/vehicle/stop.sh
```

`run.sh` 设置 linuxfb、tslib 和日志路径；`stop.sh` 先发 SIGTERM，等待正常清理，超时后再 SIGKILL。

## 运行时行为

- `QLockFile` 保证单实例；第二个实例直接退出；
- 正常退出走 `SIGINT/SIGTERM → exit flag → Qt quit → aboutToQuit → 停止 aplay → app_shutdown`；
- 父进程被强杀时，aplay 由 `PR_SET_PDEATHSIG=SIGKILL` 终止；
- 不再使用 `aplay.pid` 或启动时 PID 扫描；
- 音频后端当前仍是 `aplay`，支持 WAV 播放列表、上一首/下一首、循环和自动续播；
- 音量通过 ALSA mixer 控制 Headphone/Speaker。

## 已知边界

- 车辆数据当前为 mock；真实 CAN 未接入；
- 设置页、视频、轨迹/地图、倒车影像和网络尚未完成；
- `aplay` 不提供 seek/进度，进度功能需要替换为 FFmpeg/GStreamer 等后端；
- 板端实机状态以现场日志和测试为准，不能仅凭源码或历史截图判定通过。
