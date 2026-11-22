#!/bin/sh
# 停止当前车机主程序，并清理单实例锁
# 只处理 /opt/vehicle/bin/vehicle_ui

# 依据实际可执行文件识别 UI，避免 ps 截断或同名命令行误匹配。
vehicle_pids()
{
    for entry in /proc/[0-9]*/exe; do
        executable=$(readlink "$entry" 2>/dev/null)
        case "$executable" in
            /opt/vehicle/bin/vehicle_ui|'/opt/vehicle/bin/vehicle_ui (deleted)')
                pid=${entry#/proc/}
                echo "${pid%/exe}"
                ;;
        esac
    done
}

for pid in $(vehicle_pids); do
    kill "$pid" 2>/dev/null
done

# SIGTERM -> 信号标志 -> UI tick -> aboutToQuit -> app_shutdown。
# 音频最多等待约 2s，GPS read 最多等待约 1s；先给正常清理 5s。
attempt=0
while [ "$attempt" -lt 5 ]; do
    remaining=$(vehicle_pids)
    [ -z "$remaining" ] && break
    sleep 1
    attempt=$((attempt + 1))
done
for pid in $(vehicle_pids); do
    kill -KILL "$pid" 2>/dev/null
done
remaining=$(vehicle_pids)
if [ -n "$remaining" ]; then
    sleep 1
    remaining=$(vehicle_pids)
fi
if [ -n "$remaining" ]; then
    echo "vehicle_ui still present; retaining lock file: $remaining" >&2
    exit 1
fi

rm -f /opt/vehicle/run/vehicle_ui.lock

echo "vehicle_ui stopped"
