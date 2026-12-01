cmake_minimum_required(VERSION 3.16)    # 要求cmake版本大于3.16

project(vehicle_app VERSION 0.1 LANGUAGES C CXX)    # 项目名、项目版本、项目语言

set(CMAKE_C_STANDARD 11)             # 指定 C11 编译标准
set(CMAKE_C_STANDARD_REQUIRED ON)    # 必须使用指定编译标准
set(CMAKE_CXX_STANDARD 11)           # 指定 C++11 编译标准
set(CMAKE_CXX_STANDARD_REQUIRED ON)  # 必须使用指定编译标准

find_package(Threads REQUIRED)       # 查找线程库
find_package(Qt5 COMPONENTS Widgets Multimedia MultimediaWidgets REQUIRED)  # 查找 Qt5 相关组件库
find_package(ALSA REQUIRED)          # 查找 ALSA 库

# 将源码文件制作为静态库
add_library(vehicle_core STATIC
    src/app/app.c
    src/hal/mock/vehicle_data.c
    src/services/settings.c
    src/services/log.c
    src/services/vehicle_warnings.c
    src/services/gps_service.c
    src/services/nmea.c
    src/services/gps_queue.c
    src/services/audio_mixer.c
    src/services/audio_policy.c
)

# 指定 include 头文件查找目录 src, PUBLIC 表示让任何链接了该库的目标自动获得
target_include_directories(vehicle_core PUBLIC
    src
)
# vehicle_core 库链接相关库, PUBLIC 表示让任何链接了该库的目标自动获得
target_link_libraries(vehicle_core PUBLIC
    Threads::Threads
    asound
)

# C 可执行文件
add_executable(vehicle_app
    src/main.c
)
# 链接 C 相关库
target_link_libraries(vehicle_app PRIVATE
    vehicle_core
)
# C++ 可执行文件
add_executable(vehicle_ui
    src/ui/main.cpp
)

# 链接 C++ 相关库
target_link_libraries(vehicle_ui PRIVATE
    vehicle_core
    Qt5::Widgets
    Qt5::Multimedia
    Qt5::MultimediaWidgets
)

add_executable(probe_video
    src/ui/video_probe.cpp
)
target_link_libraries(probe_video PRIVATE
    vehicle_core
    Qt5::Widgets
    Qt5::Multimedia
    Qt5::MultimediaWidgets
)