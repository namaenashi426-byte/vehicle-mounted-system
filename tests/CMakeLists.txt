# 这些目标只在显式启用的 Linux 主机回归中构建，不连接板端设备。
foreach(name nmea audio_policy settings gps_service)
    add_executable(test_${name} test_${name}.c)
    target_link_libraries(test_${name} PRIVATE vehicle_core)
    target_compile_options(test_${name} PRIVATE -Wall -Wextra -Wformat=2)
    add_test(NAME ${name} COMMAND test_${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 20)
endforeach()
target_link_options(test_settings PRIVATE -Wl,--wrap=fsync -Wl,--wrap=rename)
target_link_options(test_gps_service PRIVATE -Wl,--wrap=pthread_mutex_destroy)

# 真实音量实现 + 内存 ALSA 替身：无需主机安装声卡库，测试不会接触实际设备。
# 仅此目标先搜索 tests/alsa；生产 vehicle_audio 继续使用 SDK 的真实 ALSA 头文件。
add_executable(test_audio_mixer test_audio_mixer.c
    ../src/services/audio_mixer.c ../src/services/log.c)
target_include_directories(test_audio_mixer PRIVATE . ../src)
target_compile_options(test_audio_mixer PRIVATE -Wall -Wextra -Wformat=2)
add_test(NAME audio_mixer COMMAND test_audio_mixer)
set_tests_properties(audio_mixer PROPERTIES TIMEOUT 10)

# 单独编译 app 的测试实例，编译期路径指向构建目录，GPS 用测试替身。
# 生产 vehicle_core 的 /opt/vehicle 路径和 UART 实现不受这些定义影响。
add_executable(test_app
    test_app.c
    ../src/app/app.c
    ../src/services/settings.c
    ../src/services/log.c
    ../src/services/vehicle_warnings.c
    ../src/hal/mock/vehicle_data.c
)
target_include_directories(test_app PRIVATE ../src)
target_compile_definitions(test_app PRIVATE
    SETTINGS_DIR="${CMAKE_CURRENT_BINARY_DIR}/app-config"
    SETTINGS="${CMAKE_CURRENT_BINARY_DIR}/app-config/settings.conf"
)
target_compile_options(test_app PRIVATE -Wall -Wextra -Wformat=2)
target_link_libraries(test_app PRIVATE Threads::Threads)
target_link_options(test_app PRIVATE -Wl,--wrap=fopen -Wl,--wrap=fclose)
add_test(NAME app_startup COMMAND test_app)
set_tests_properties(app_startup PROPERTIES TIMEOUT 10)

find_package(Python3 3.9 COMPONENTS Interpreter REQUIRED)
add_executable(stop_fixture stop_fixture.c)
add_test(NAME deploy_scripts COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_deploy.py ${PROJECT_SOURCE_DIR} $<TARGET_FILE:stop_fixture>)
set_tests_properties(deploy_scripts PROPERTIES TIMEOUT 20)
