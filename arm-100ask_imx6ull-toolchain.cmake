# 1. 必须设置：告诉 CMake 正在进行交叉编译，并指定目标系统名称
set(CMAKE_SYSTEM_NAME Linux)       # 目标操作系统，例如 Linux, Windows, QNX, Android 等
set(CMAKE_SYSTEM_PROCESSOR arm)    # 目标处理器架构，例如 arm, aarch64, x86_64 等

# 定义根目录变量，后续只需要用 ${} 展开
set(TOOLCHAIN_ROOT /home/namaenashi/100ask_imx6ull-sdk/ToolChain/arm-buildroot-linux-gnueabihf_sdk-buildroot)

# 2. 核心设置：指定交叉编译器的完整路径或名称
set(CMAKE_C_COMPILER ${TOOLCHAIN_ROOT}/bin/arm-buildroot-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER ${TOOLCHAIN_ROOT}/bin/arm-buildroot-linux-gnueabihf-g++)

# 3. 强烈建议设置：指定目标系统的根目录 (sysroot)
# 这能确保 CMake 在正确的位置查找目标系统的头文件和库
set(CMAKE_SYSROOT ${TOOLCHAIN_ROOT}/arm-buildroot-linux-gnueabihf/sysroot)

# 4. 关键调整：指导 CMake 的 find_xxx() 命令在何处搜索
# 避免误用宿主机（Host）的库和头文件
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)    # 程序在宿主机找
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)     # 库只在目标环境找
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)     # 头文件只在目标环境找