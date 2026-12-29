# SPDX-License-Identifier: GPL-3.0-only
# 独立检查 GNU ABI、x64、C/C++、静态链接及 Windows API，不使用游戏资产。
cmake_minimum_required(VERSION 3.20)
project(FYToolchainProbe LANGUAGES C CXX)
if(NOT WIN32 OR NOT MINGW OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Windows x64 MinGW-w64 required")
endif()
add_executable(toolchain_probe probe.c probe.cpp)
target_compile_options(toolchain_probe PRIVATE -pthread)
target_link_options(toolchain_probe PRIVATE -static -pthread)
target_link_libraries(toolchain_probe PRIVATE winpthread m)
