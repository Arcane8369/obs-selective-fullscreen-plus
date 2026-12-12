cmake_minimum_required(VERSION 3.28)

project(obs-selective-fullscreen-plus
    VERSION 0.4.0
    DESCRIPTION "Selective Fullscreen+ - OBS 选择性全屏合成源，支持工具窗口与进程音频"
    LANGUAGES C CXX
)

if(NOT WIN32)
    message(FATAL_ERROR "本项目仅支持 Windows（依赖 Win32 / D3D11 / WGC / WASAPI）。")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "OBS x64 插件必须 64 位构建。")
endif()

# ---------------------------------------------------------------------------
# 静态 CRT（/MT）
#
# 插件用本机 VS 工具集编译，与 OBS 自带的 vcruntime140.dll 未必同版本。
# 静态链接可彻底避免运行库不匹配导致的加载失败。
# ---------------------------------------------------------------------------
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
find_package(OBS REQUIRED)

# ---------------------------------------------------------------------------
# plugin-support.c：从模板生成，提供 PLUGIN_NAME / PLUGIN_VERSION / obs_log
# ---------------------------------------------------------------------------
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/plugin-support.c.in"
    "${CMAKE_CURRENT_BINARY_DIR}/plugin-support.c"
    @ONLY
)

# ---------------------------------------------------------------------------
# 目标
# ---------------------------------------------------------------------------
add_library(${PROJECT_NAME} MODULE
    src/plugin-main.cpp
    src/composite-source.cpp
    src/window-tracker.cpp
    src/window-tracker.h
    src/wgc-capture.cpp
    src/wgc-capture.h
    src/audio-mixer.cpp
    src/audio-mixer.h
    src/audio-targets.cpp
    src/audio-targets.h
    src/process-audio.cpp
    src/process-audio.h
    "${CMAKE_CURRENT_BINARY_DIR}/plugin-support.c"
)

target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"   # 必须在前：提供 obsconfig.h
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    PTW32_STATIC_LIB
)

target_compile_options(${PROJECT_NAME} PRIVATE
    /utf-8                 # 源码含中文注释，必须显式指定，否则按 GBK 误解析
    /W3
    /permissive-
    /Zc:__cplusplus
    /std:c++20
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    OBS::libobs
    d3d11
    dxgi
    dwmapi
    ole32
    windowsapp             # WinRT / WGC
    mmdevapi               # ActivateAudioInterfaceAsync（WASAPI 进程回环）
    propsys                # PROPVARIANT
)

set_target_properties(${PROJECT_NAME} PROPERTIES
    OUTPUT_NAME "obs-selective-fullscreen-plus"
    PREFIX ""              # 不生成 libobs-... 前缀
    FOLDER "plugins"
)

# ---------------------------------------------------------------------------
# 安装布局：插件包目录，dll 放在 bin/64bit/ 下
#
#   <prefix>/obs-studio/plugins/<Plugin>/bin/64bit/<Plugin>.dll
#   <prefix>/obs-studio/plugins/<Plugin>/data/locale/*.ini
#
# 这是 OBS 官方插件包的经典布局（loader 先找 bin/64bit 再找根目录），
# 从 OBS 27 到 33 都能识别，旧版 OBS 同样可用。根目录直接放 dll 的新布局
# 只有较新的 OBS 支持，所以这里以兼容性优先。
#
# 于是 `cmake --install ... --prefix "C:/ProgramData"` 落到
#   C:\ProgramData\obs-studio\plugins\obs-selective-fullscreen-plus\
# 便携版把 prefix 指向 OBS 根目录，落到 <OBS>/plugins/obs-selective-fullscreen-plus/
# ---------------------------------------------------------------------------
set(SSF_BUNDLE_DIR "obs-studio/plugins/obs-selective-fullscreen-plus")

install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION "${SSF_BUNDLE_DIR}/bin/64bit"
    LIBRARY DESTINATION "${SSF_BUNDLE_DIR}/bin/64bit"
)

install(DIRECTORY data/
    DESTINATION "${SSF_BUNDLE_DIR}/data"
    FILES_MATCHING PATTERN "*.ini"
)

# ---------------------------------------------------------------------------
# 便捷目标：构建后直接装到系统插件目录（需显式开启）
# ---------------------------------------------------------------------------
option(SSF_INSTALL_TO_SYSTEM "构建后复制到 %ProgramData%\\obs-studio\\plugins" OFF)
if(SSF_INSTALL_TO_SYSTEM)
    set(SSF_PROGRAM_DATA "$ENV{ProgramData}" CACHE PATH "%ProgramData% 路径")
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${SSF_PROGRAM_DATA}/obs-studio/plugins/obs-selective-fullscreen-plus/bin/64bit"
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${SSF_PROGRAM_DATA}/obs-studio/plugins/obs-selective-fullscreen-plus/data/locale"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${PROJECT_NAME}>"
                "${SSF_PROGRAM_DATA}/obs-studio/plugins/obs-selective-fullscreen-plus/bin/64bit/obs-selective-fullscreen-plus.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/data/locale"
                "${SSF_PROGRAM_DATA}/obs-studio/plugins/obs-selective-fullscreen-plus/data/locale"
        COMMENT "已复制插件到 ${SSF_PROGRAM_DATA}/obs-studio/plugins/obs-selective-fullscreen-plus"
    )
endif()

# ---------------------------------------------------------------------------
# 枚举放行逻辑的独立验证程序（纯 Win32，不依赖 OBS / 不依赖游戏）
# ---------------------------------------------------------------------------
add_executable(enum-test EXCLUDE_FROM_ALL
    tests/enum-test.cpp
    src/window-tracker.cpp
)
target_include_directories(enum-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(enum-test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(enum-test PRIVATE /utf-8 /W3 /Zc:__cplusplus /std:c++20)
target_link_libraries(enum-test PRIVATE user32 dwmapi)

# 测试用工具窗口宿主：端到端验证「放行工具窗口 → 合成输出」
add_executable(tool-window-fixture EXCLUDE_FROM_ALL tests/tool-window-fixture.cpp)
target_compile_definitions(tool-window-fixture PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(tool-window-fixture PRIVATE /utf-8 /W3)
target_link_libraries(tool-window-fixture PRIVATE user32 gdi32)

# 窗口属性探针：核对目标窗口的 ExStyle / 进程 / 尺寸
add_executable(window-probe EXCLUDE_FROM_ALL tests/window-probe.cpp)
target_compile_definitions(window-probe PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(window-probe PRIVATE /utf-8 /W3)
target_link_libraries(window-probe PRIVATE user32)

# 应用名 → 进程解析的独立验证：不依赖 OBS、不碰 WASAPI，
# 用「自己派生自己」造出确定的父子同名进程来验证根 PID 归约
add_executable(audio-targets-test EXCLUDE_FROM_ALL
    tests/audio-targets-test.cpp
    src/audio-targets.cpp
)
target_include_directories(audio-targets-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(audio-targets-test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(audio-targets-test PRIVATE /utf-8 /W3 /Zc:__cplusplus /std:c++20)

# 进程回环本身的验证：需要链接 libobs（只为 blog 与 speaker_layout），
# 运行时要把 OBS 的 bin/64bit 放进 PATH 以找到 obs.dll
add_executable(audio-loopback-test EXCLUDE_FROM_ALL
    tests/audio-loopback-test.cpp
    src/process-audio.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/plugin-support.c"
)
target_include_directories(audio-loopback-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_definitions(audio-loopback-test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(audio-loopback-test PRIVATE /utf-8 /W3 /Zc:__cplusplus /std:c++20)
target_link_libraries(audio-loopback-test PRIVATE OBS::libobs ole32 mmdevapi propsys)

# plugin-support.c 由 configure_file 生成，自测程序直接用同一份
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/plugin-support.c"
    PROPERTIES GENERATED TRUE)

message(STATUS "----------------------------------------------------------")
message(STATUS "Selective Fullscreen+ ${PROJECT_VERSION}")
message(STATUS "  生成器      : ${CMAKE_GENERATOR}")
message(STATUS "  OBS 安装    : ${OBS_INSTALL_DIR}")
message(STATUS "  OBS 源码    : ${OBS_SOURCE_DIR}")
message(STATUS "  构建类型    : ${CMAKE_BUILD_TYPE}")
message(STATUS "----------------------------------------------------------")
