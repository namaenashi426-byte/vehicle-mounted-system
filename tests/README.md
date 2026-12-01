# 基线回归测试

这些测试验证本轮修复的行为；测试文件不是学习者的新作业，也不代表学习者已完成成果检验。

## 构建与运行（WSL/Linux）

在项目根目录执行，构建产物放在独立临时目录：

```bash
cmake -S . -B /tmp/vehicle-host-tests \
  -DVEHICLE_BUILD_UI=OFF -DVEHICLE_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/vehicle-host-tests --parallel 4
ctest --test-dir /tmp/vehicle-host-tests --output-on-failure -V
```

主机需要已有的 C/C++ 编译器、CMake、pthread，无需 Qt/ALSA 开发包，也无需 Python。测试路径与板端配置隔离，不读取或写入 `/opt/vehicle`。

可选的内存与未定义行为检查：用另一个构建目录，并在生成时加 `-DVEHICLE_ENABLE_SANITIZERS=ON`。这不是学习验收的额外门槛。

## 覆盖与边界

| 测试 | 观察到的行为 | 不能替代的实机验证 |
|---|---|---|
| nmea | 整数/小数秒、毫秒精度、no-fix、方向/范围/异常数值、错误输出清零 | 接收机搜星和真实坐标精度 |
| trip_recorder | 文件创建、有效点写入、1m 去重、无效点忽略、距离范围 | 真实 GPS 漂移、长时间文件增长、掉电写损 |
| audio_mixer | 真实音量实现配内存控件；两路联动、五个位置的部分写失败、逐声道恢复、恢复失败、只读查询、空列表/缺控件 | 板上 ALSA 控件、耳机/喇叭实际响度、触摸时序 |
| settings | 往返、CRLF、旧键兼容、新键优先、两路音量取较小值迁移、同步/rename 失败、临时文件回收 | 开发板文件系统掉电行为 |
| gps_service | 伪终端字节流、跨 read、非阻塞取数、GGA+RMC 合并、RMC 3 秒过期、停止时限、重复启停、mutex 正确销毁 | 板端 UART 电气连接/真实接收机时序 |
| app_startup | 配置重开失败、字面 `%` 输出、缺失配置默认值、GPS 可选路径 | Qt、显示和实际硬件初始化 |

故障注入只链接到测试目标。`--wrap=fsync/rename/fopen/fclose/pthread_mutex_destroy` 不进入生产二进制。伪终端由测试创建和回收。

音量测试用的接口替身位于 `tests/alsa/asoundlib.h` 和 `test_audio_mixer.c`，只供 `test_audio_mixer` 搜索和链接；板端的 `vehicle_audio` 使用 SDK 中真实的 ALSA 头文件和库。主机上不需要安装 ALSA 开发包，也不会打开真实声卡。

不要把主机全部通过记成“已上板验收”。历史基线见 [2026-11-19过程记录](../GPT工作产物/GPT-Review-20261119/README.md)，音量联动与注释修订见 [2026-11-22过程记录](../GPT工作产物/音量联动与注释修订_20261122/README.md)。
