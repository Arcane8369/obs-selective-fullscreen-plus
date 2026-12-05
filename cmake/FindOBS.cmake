# FindOBS.cmake
#
# 定位一个已安装的 OBS Studio，并为 out-of-tree 插件构建提供可链接的 libobs。
#
# 为什么需要自定义查找：
#   OBS 安装包只分发 DLL/PDB，不含头文件和导入库。libobs 头文件取自 OBS 源码树
#   （与安装版本严格同 tag），导入库 obs.lib 在配置阶段用 dumpbin + lib.exe
#   从 obs.dll 的导出表现场生成。
#
# 可覆盖的缓存变量：
#   OBS_INSTALL_DIR  OBS 安装根目录（含 bin/64bit/obs.dll）
#   OBS_SOURCE_DIR   OBS 源码目录（含 libobs/obs.h），默认指向 _deps/obs-studio-33.0.1
#
# 结果：
#   OBS_FOUND
#   OBS::libobs          imported target（头文件路径 + obs.lib）
#   OBS_WINRT_DLL        libobs-winrt.dll 路径（WGC 后端运行期依赖，缺失则 WGC 不可用）
#   OBS_NATIVE_PLUGIN    obs-plugins/64bit 路径（安装用）

include(FindPackageHandleStandardArgs)

# ---------------------------------------------------------------- 安装目录

if(NOT OBS_INSTALL_DIR)
    set(_obs_candidates
        "D:/Program Files (x86)/Steam/steamapps/common/OBS Studio"
        "C:/Program Files/obs-studio"
        "C:/Program Files (x86)/obs-studio"
    )
    foreach(_cand IN LISTS _obs_candidates)
        if(EXISTS "${_cand}/bin/64bit/obs.dll")
            set(OBS_INSTALL_DIR "${_cand}" CACHE PATH "OBS Studio 安装目录" FORCE)
            break()
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------- 源码目录

if(NOT OBS_SOURCE_DIR)
    # 优先环境变量，其次本仓库 _deps，最后允许借用同级项目的源码副本
    if(DEFINED ENV{OBS_SOURCE_DIR})
        set(_src_candidates "$ENV{OBS_SOURCE_DIR}")
    endif()
    list(APPEND _src_candidates
        "${CMAKE_CURRENT_LIST_DIR}/../_deps/obs-studio-33.0.1"
        "${CMAKE_CURRENT_LIST_DIR}/../_deps/obs-studio"
        "${CMAKE_CURRENT_LIST_DIR}/../../advanced-window-capture/_deps/obs-studio-33.0.1"
    )
    foreach(_cand IN LISTS _src_candidates)
        if(EXISTS "${_cand}/libobs/obs.h")
            get_filename_component(_abs "${_cand}" ABSOLUTE)
            set(OBS_SOURCE_DIR "${_abs}" CACHE PATH "OBS 源码目录（提供 libobs 头文件）" FORCE)
            break()
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------- 校验

if(OBS_INSTALL_DIR)
    set(OBS_OBS_DLL   "${OBS_INSTALL_DIR}/bin/64bit/obs.dll")
    set(OBS_WINRT_DLL "${OBS_INSTALL_DIR}/bin/64bit/libobs-winrt.dll")
    set(OBS_NATIVE_PLUGIN "${OBS_INSTALL_DIR}/obs-plugins/64bit")
endif()

find_package_handle_standard_args(OBS
    REQUIRED_VARS OBS_INSTALL_DIR OBS_OBS_DLL OBS_SOURCE_DIR
    REASON_FAILURE_MESSAGE "未找到 OBS。请设置 -DOBS_INSTALL_DIR=<OBS 安装目录> 与 -DOBS_SOURCE_DIR=<OBS 源码目录>。源码可用：git clone --depth 1 --branch 33.0.1 https://github.com/obsproject/obs-studio.git _deps/obs-studio-33.0.1"
)

if(NOT OBS_FOUND)
    return()
endif()

# ---------------------------------------------------------------- 生成导入库

set(OBS_IMPORT_DIR "${CMAKE_BINARY_DIR}/import")
set(OBS_IMPORT_LIB "${OBS_IMPORT_DIR}/obs.lib")

if(NOT EXISTS "${OBS_IMPORT_LIB}" OR "${OBS_OBS_DLL}" IS_NEWER_THAN "${OBS_IMPORT_LIB}")
    message(STATUS "[OBS] 正在从 obs.dll 生成导入库（首次配置或 obs.dll 已更新）...")
    find_program(_PWSH NAMES pwsh powershell REQUIRED)
    execute_process(
        COMMAND "${_PWSH}" -NoProfile -ExecutionPolicy Bypass
                -File "${CMAKE_CURRENT_LIST_DIR}/../tools/gen-import-lib.ps1"
                -ObsDll "${OBS_OBS_DLL}"
                -OutLib "${OBS_IMPORT_LIB}"
        RESULT_VARIABLE _gen_result
        OUTPUT_VARIABLE _gen_out
        ERROR_VARIABLE  _gen_err
    )
    if(NOT _gen_result EQUAL 0 OR NOT EXISTS "${OBS_IMPORT_LIB}")
        message(FATAL_ERROR "[OBS] 生成导入库失败：\n${_gen_out}\n${_gen_err}")
    endif()
    message(STATUS "[OBS] 导入库已生成: ${OBS_IMPORT_LIB}")
endif()

# ---------------------------------------------------------------- imported target

if(NOT TARGET OBS::libobs)
    # 用 INTERFACE 目标而不是 IMPORTED STATIC：
    #   STATIC IMPORTED 会把 IMPORTED_LOCATION 当成库文件传给链接器，
    #   而这里可链接的产物是现场生成的 obs.lib（obs.dll 本身不可直接链接）。
    add_library(OBS::libobs INTERFACE IMPORTED GLOBAL)
    set_target_properties(OBS::libobs PROPERTIES
        INTERFACE_LINK_LIBRARIES "${OBS_IMPORT_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES
            "${CMAKE_CURRENT_LIST_DIR}/../include;${OBS_SOURCE_DIR}/libobs;${OBS_SOURCE_DIR}/libobs/util;${OBS_SOURCE_DIR}/libobs-winrt;${OBS_SOURCE_DIR}/deps/w32-pthreads"
    )
endif()

# ---------------------------------------------------------------- ABI 提示

if(NOT EXISTS "${OBS_WINRT_DLL}")
    message(WARNING
        "[OBS] 未找到 libobs-winrt.dll，WGC 后端将不可用（插件会自动只用 BitBlt）。\n"
        "      路径: ${OBS_WINRT_DLL}")
else()
    # 只做存在性提示；导出符号的完整核对由 tools/check-abi.ps1 完成
    message(STATUS "[OBS] libobs-winrt.dll 已找到（WGC 后端可用）")
endif()

message(STATUS "[OBS] 安装目录 : ${OBS_INSTALL_DIR}")
message(STATUS "[OBS] 源码目录 : ${OBS_SOURCE_DIR}")
