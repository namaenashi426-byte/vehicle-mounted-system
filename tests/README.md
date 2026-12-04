# 主机回归测试

本目录保留六类 Linux 主机测试，检查解析、行程记录、配置、GPS 线程、音量控制和应用启动。测试文件按被测模块组织；历史版本由 Git 保留。

## 当前构建入口状态

截至 2026-12-04，顶层 `CMakeLists.txt` 没有调用 `enable_testing()` 或 `add_subdirectory(tests)`，也没有实现旧文档中的 `VEHICLE_BUILD_UI`、`VEHICLE_BUILD_TESTS`、`VEHICLE_ENABLE_SANITIZERS` 选项。因此，本目录的测试源码虽然仍在，已经不能按旧版 README 的步骤一次性配置和运行整套测试。

`tests/CMakeLists.txt` 使用顶层定义的 `vehicle_core` 和 `Threads::Threads`，也不是可以单独执行 `cmake -S tests` 的独立项目。当前顶层还会无条件查找 Qt/ALSA，不能用旧选项跳过这些依赖。

恢复主机测试入口、整理核心库依赖后，才应重新提供并验证统一运行命令。历史通过记录不能当作当前整套测试已经通过。

## 覆盖与边界

下表说明现有测试源码检查的内容，以及它们不能代替的实机验证。

| 测试 | 检查内容 | 不能替代的实机验证 |
|---|---|---|
| nmea | GGA 定位与 RMC 日期/速度、毫秒精度、no-fix、方向/范围/异常数值、错误输出清零 | 接收机搜星和真实坐标精度 |
| trip_recorder | 文件创建、有效点写入、1m 去重、质量门控、断段、续写、新建行程、摘要/轨迹读取和 GPX 时间导出 | 真实 GPS 漂移、长时间文件增长、掉电写损及第三方 GPX 兼容性 |
| audio_mixer | 真实音量实现配内存控件；两路联动、五个位置的部分写失败、逐声道恢复、恢复失败、只读查询、空列表/缺控件 | 板上 ALSA 控件、耳机/喇叭实际响度、触摸时序 |
| settings | 往返、CRLF、旧键兼容、新键优先、两路音量取较小值迁移、同步/rename 失败、临时文件回收 | 开发板文件系统掉电行为 |
| gps_service | 伪终端字节流、跨 read、非阻塞取数、GGA+RMC 合并、RMC 3 秒过期、停止时限、重复启停、mutex 正确销毁 | 板端 UART 电气连接/真实接收机时序 |
| app_startup | 配置重开失败、字面 `%` 输出、缺失配置默认值、GPS 可选路径 | Qt、显示和实际硬件初始化 |

故障注入只链接到测试目标。`--wrap=fsync/rename/fopen/fclose/pthread_mutex_destroy` 不进入生产二进制。伪终端由测试创建和回收。

音量测试用的接口替身位于 `tests/alsa/asoundlib.h` 和 `test_audio_mixer.c`，只供 `test_audio_mixer` 搜索和链接，不打开真实声卡；生产代码的 `vehicle_core` 使用 SDK 中真实的 ALSA 头文件和库。

历史测试日志保存在本地工作区的过程材料中，按 `.gitignore` 排除，没有随源码仓库发布。项目现状、交叉编译与板端部署见 [项目 README](../README.md)。
