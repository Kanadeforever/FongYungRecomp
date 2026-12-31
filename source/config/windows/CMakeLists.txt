# SPDX-License-Identifier: GPL-3.0-only
# 构建真正的 Windows x64 宿主；SDL 和 FreeType 由同一套工具链从固定源码构建。
cmake_minimum_required(VERSION 3.20)
project(FongYungRecomp LANGUAGES C CXX)
if(NOT WIN32 OR NOT MINGW OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "需要 Windows x64 MinGW-w64 GNU ABI 工具链，不支持 MSVC ABI")
endif()
# 使用静态库，避免额外复制 SDL、FreeType 运行库；Vulkan 加载器由 SDL 动态加载。
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_GPU ON CACHE BOOL "" FORCE)
set(SDL_VULKAN ON CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
foreach(feature ZLIB BZIP2 PNG HARFBUZZ BROTLI)
    set(FT_DISABLE_${feature} ON CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${FY_SDL}" "${CMAKE_BINARY_DIR}/sdl" EXCLUDE_FROM_ALL)
add_subdirectory("${FY_FT}" "${CMAKE_BINARY_DIR}/freetype" EXCLUDE_FROM_ALL)
# 源文件列表由固定生成报告导出，不能自动 glob 遗留的生成 C。
include("${FY_INPUTS}")
# 在链接时嵌入玩家本地提取的图标，保留可执行文件尾部的 COFF 符号及长节名。
enable_language(RC)
get_filename_component(FY_WORK "${FY_INPUTS}" DIRECTORY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/game.rc" "1 ICON \"${FY_WORK}/FongYung.ico\"\r\n")
# 双击运行不弹出控制台，诊断入口仍可通过重定向记录输出。
add_executable(FongYungRecomp WIN32 "${CMAKE_CURRENT_BINARY_DIR}/game.rc" "${CMAKE_CURRENT_SOURCE_DIR}/../../src/windows_start.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/dev_menu.c" ${FY_SOURCES} "${FY_HLE}/win/posix.c")
target_include_directories(FongYungRecomp PRIVATE
    "${FY_INCLUDE}" "${FY_HLE}" "${FY_HLE}/win"
    "${FY_SDL}/src/render/gpu/shaders")
set_target_properties(FongYungRecomp PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
# 上游 Windows POSIX 适配层提供 VirtualAlloc、文件路径及时间接口。
# 强制引入该头文件，保证所有 HLE 单元使用同一套平台约定。
target_compile_options(FongYungRecomp PRIVATE
    "$<$<COMPILE_LANGUAGE:C>:-fno-strict-aliasing;-pthread;-include;${FY_HLE}/win/posix.h;-finput-charset=UTF-8>")
target_compile_definitions(FongYungRecomp PRIVATE RECOMP_TRACE FY_SAMPLE_PROVIDED=${FY_PROVIDED})
# CMake 自动传递 SDL 静态库依赖的 Windows 系统库。
# winpthread 来自 MinGW-w64 工具链，禁止链接 Linux libdl。
target_link_options(FongYungRecomp PRIVATE -static -pthread)
target_link_libraries(FongYungRecomp PRIVATE SDL3::SDL3-static freetype winpthread m user32)
# 由构建工具检查 SDL 生成的配置头，避免 CMake 子目录变量作用域差异。

# 调试和分析模式保留 DWARF 行号与栈帧。分析模式额外归档独立符号供离线定位。
if(FY_VARIANT STREQUAL "release")
    target_compile_options(FongYungRecomp PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O2>")
    target_link_options(FongYungRecomp PRIVATE -s)
elseif(FY_VARIANT STREQUAL "debug")
    target_compile_options(FongYungRecomp PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O0;-gdwarf-4;-fno-omit-frame-pointer;-UNDEBUG>")
elseif(FY_VARIANT STREQUAL "profile")
    target_compile_options(FongYungRecomp PRIVATE "$<$<COMPILE_LANGUAGE:C>:-O2;-gdwarf-4;-fno-omit-frame-pointer>")
    add_custom_command(TARGET FongYungRecomp POST_BUILD
        COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug "$<TARGET_FILE:FongYungRecomp>"
                "$<TARGET_FILE_DIR:FongYungRecomp>/FongYungRecomp.debug" VERBATIM)
else()
    message(FATAL_ERROR "未知的游戏构建类型")
endif()
