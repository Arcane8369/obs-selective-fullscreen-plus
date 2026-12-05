/*
 * obsconfig.h —— libobs 构建期配置头的手写替代版本
 *
 * 背景：
 *   官方 libobs 头文件 `obs-config.h` 会 `#include "obsconfig.h"`，而该文件由
 *   OBS 的 CMake 流程从 `libobs/obsconfig.h.in` 生成。本插件是 out-of-tree 构建，
 *   不跑 OBS 的 configure，因此提供这份等价文件。
 *
 * 取值说明：
 *   OBS_INSTALL_PREFIX 在 OBS 官方构建里是通过编译定义传入的（不在 .in 模板里），
 *   这里定义为空串，使 OBS_INSTALL_DATA_PATH 展开为 "/data"（仅用于拼路径展示，
 *   插件运行期不依赖它）。
 *
 * 若将来升级到别的 OBS 版本，请对照该版本 libobs/obsconfig.h.in 核对本文件。
 *
 * 对应 OBS 版本：33.0.1（git tag 33.0.1）
 */

#pragma once

#define OBS_DATA_PATH "data"
#define OBS_PLUGIN_PATH "obs-plugins/64bit"
#define OBS_PLUGIN_DESTINATION "obs-plugins"

#ifndef OBS_INSTALL_PREFIX
#define OBS_INSTALL_PREFIX ""
#endif

#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
