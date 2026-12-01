#!/bin/sh
# 车机主程序启动脚本
trap '' HUP
export QT_QPA_PLATFORM=linuxfb
export QT_QPA_GENERIC_PLUGINS=tslib:/dev/input/event1
mkdir -p /opt/vehicle/logs /opt/vehicle/run /opt/vehicle/config /opt/vehicle/media || exit 1
# 关闭 evbug 输入事件打印，避免每次触摸刷串口日志。
rmmod evbug 2>/dev/null || true
cd /opt/vehicle || exit 1

if [ ! -x /opt/vehicle/bin/vehicle_ui ]; then
    echo "vehicle_ui is missing or not executable: /opt/vehicle/bin/vehicle_ui" >&2
    exit 1
fi

LOCK=/opt/vehicle/run/vehicle_ui.lock
if [ -f "$LOCK" ]; then
    pid=$(head -n 1 "$LOCK" 2>/dev/null)
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        echo "vehicle_ui already running: PID $pid"
        echo "stop it first: /opt/vehicle/stop.sh"
        exit 1
    fi
    rm -f "$LOCK"
fi

exec /opt/vehicle/bin/vehicle_ui >> /opt/vehicle/logs/vehicle.log 2>&1
