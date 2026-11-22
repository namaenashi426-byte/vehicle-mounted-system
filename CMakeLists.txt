cmake_minimum_required(VERSION 3.16)    # 要求 CMake 版本不低于 3.16

project(vehicle_app VERSION 0.1 LANGUAGES C CXX)    # 项目名、项目版本、项目语言

set(CMAKE_C_STANDARD 11)             # 指定 C11 编译标准
set(CMAKE_C_STANDARD_REQUIRED ON)    # 必须使用指定编译标准
set(CMAKE_CXX_STANDARD 11)           # 指定 C++11 编译标准
set(CMAKE_CXX_STANDARD_REQUIRED ON)  # 必须使用指定编译标准

# 默认构建板端程序；在主机测试时显式关闭 UI，可不安装 Qt/ALSA 开发库。
# option 创建 CMake 缓存开关，可用 -D变量名=ON/OFF 修改，不是运行时的界面选项。
option(VEHICLE_BUILD_UI "Build the board Qt/ALSA UI" ON)
option(VEHICLE_BUILD_TESTS "Build Linux host regression tests" OFF)
option(VEHICLE_ENABLE_SANITIZERS "Enable host address/undefined sanitizers" OFF)

if(VEHICLE_ENABLE_SANITIZERS)
    if(CMAKE_CROSSCOMPILING OR NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Sanitizers are only configured for GNU/Clang host builds")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

# 核心逻辑编成静态库，命令行程序、Qt 界面和主机测试复用同一份实现。
add_library(vehicle_core STATIC
    src/app/app.c
    src/hal/mock/vehicle_data.c
    src/services/settings.c
    src/services/log.c
    src/services/vehicle_warnings.c
    src/services/gps_service.c
    src/services/nmea.c
    src/services/gps_queue.c
    src/services/audio_policy.c
)

# 指定 include 头文件查找目录 src, PUBLIC 表示让任何链接了该库的目标自动获得
target_include_directories(vehicle_core PUBLIC
    src
)
# vehicle_core 库链接相关库, PUBLIC 表示让任何链接了该库的目标自动获得
target_link_libraries(vehicle_core PUBLIC
    Threads::Threads
)

# C 可执行文件
add_executable(vehicle_app
    src/main.c
)
# 链接 C 相关库
target_link_libraries(vehicle_app PRIVATE
    vehicle_core
)
# Qt/ALSA 只属于界面与音频适配，不强迫无硬件的核心测试安装它们。
# 默认仍构建原来的 vehicle_app 和 vehicle_ui，板端使用方式不变。
if(VEHICLE_BUILD_UI)
    find_package(Qt5 COMPONENTS Widgets REQUIRED)
    find_package(ALSA REQUIRED)
    add_library(vehicle_audio STATIC src/services/audio_mixer.c)
    target_include_directories(vehicle_audio PUBLIC src PRIVATE ${ALSA_INCLUDE_DIRS})
    target_link_libraries(vehicle_audio PUBLIC ${ALSA_LIBRARIES} vehicle_core)

    add_executable(vehicle_ui src/ui/main.cpp)
    target_link_libraries(vehicle_ui PRIVATE vehicle_core vehicle_audio Qt5::Widgets)
endif()

if(VEHICLE_BUILD_TESTS)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "Regression tests require a native Linux host build")
    endif()
    enable_testing()
    add_subdirectory(tests)
endif()
