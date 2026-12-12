<h1 align="center">OBS 选择性全屏+</h1>

<p align="center">
  <b>以整块显示器为画布的采集源，只显示你指定的应用——包括 OBS 自带采集看不见的那类窗口。</b><br>
  其余像素是真透明。不用色键，不用裁剪，不用来回切场景。
</p>

> [English](README.md) | 简体中文

---

## 关于这个改版

本项目是 [bogenpirat/obs-selective-fullscreen](https://github.com/bogenpirat/obs-selective-fullscreen) 的修改版。
合成引擎、布局模型与渲染路径都是原作者的工作；本改版只增加上游有意不做的东西。署名与 GPL-2.0 义务见
[致谢与来源](#致谢与来源)。

**与上游的差异：**

| | 上游 | 本改版 |
|---|---|---|
| 源名称 | Selective Fullscreen | **Selective Fullscreen+（选择性全屏+）** |
| 源 id | `selective_fullscreen` | `selective_fullscreen_plus` |
| 插件包目录 | `obs-selective-fullscreen` | `obs-selective-fullscreen-plus` |
| `WS_EX_TOOLWINDOW` 窗口 | 完全跳过 | **可选放行**，见「包含工具窗口」 |
| 构建目标 | OBS 31.1.1 | **OBS 33.0.1**（所用 API 自 30 起稳定） |
| 构建方式 | obs-plugintemplate bootstrap（会下载依赖） | **out-of-tree**，直接链接你已安装的 OBS |
| 会话画面诊断 | — | 日志输出**首帧尺寸与非黑像素比例** |
| 音频采集 | — | **按应用采集**，可逐项开关 |

因为源 id 不同，两个插件可以同时安装，在 OBS 里是两个独立的源。对上游老用户而言没有任何行为被改变。

## 它做什么

源的画布恰好是一块显示器的尺寸。它不是显示整个桌面，而是**只合成你选中的那些应用**（按可执行文件名，例如
`notepad.exe`）的窗口——放在它们真实的屏幕位置上，按真实的 z 序叠放，并跟随窗口移动和缩放实时变化。
没有被选中窗口覆盖的像素完全透明。

```
        你的桌面                        这个源的输出
┌───────────────────────────┐      ┌───────────────────────────┐
│ ┌────────┐  ┌───────────┐ │      │ ┌────────┐                │
│ │ 记事本 │  │  Discord  │ │      │ │ 记事本 │    (透明区)    │
│ └────────┘  └─────┬─────┘ │  →   │ └────────┘                │
│    ┌──────────────┴──┐    │      │    ┌─────────────────┐    │
│    │      游戏       │    │      │    │      游戏       │    │
│    └─────────────────┘    │      │    └─────────────────┘    │
└───────────────────────────┘      └───────────────────────────┘
      （选中：notepad.exe、game.exe —— Discord 不出现）
```

每个被选中的窗口都用 [`Windows.Graphics.Capture`](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture)
**单独采集**，所以即使桌面上被别的窗口盖住，输出里它依然完整可见。

### 功能要点

- 🖥️ **显示器尺寸画布**，背景真透明（带 alpha 通道）
- 🎯 **按应用选，而不是按窗口选**——该进程的所有窗口都会被采，包括它之后新开的
- 🔎 **可按窗口标题过滤**——`chrome.exe|我的直播` 只挑那一个浏览器窗口
- 🪟 **支持工具窗口**（*新增*），见下节
- 🪟 **还原桌面行为**——位置、大小、移动、叠放顺序与桌面 1:1 一致
- 🖱️ **光标采集**，且只在光标位于选中窗口上时出现
- 🟡 **Windows 11 无黄色采集边框**
- ⏸️ **隐藏时零开销**——源不在任何场景/预览/投影里时，采集会话与窗口扫描全部关闭

### 为什么要有「包含工具窗口」

有些应用把界面放在一个独立的顶层窗口里，它带有 `WS_EX_TOOLWINDOW` 样式。Windows 把这类窗口当作辅助界面：
不进 Alt-Tab，而且——这是关键——**OBS 自己的窗口枚举会把它过滤掉**
（`libobs/util/windows/window-helpers.c` 的 `check_window_valid()`）。
结果是：你能在屏幕上看见它，却在任何采集源里都选不到它。

典型例子：游戏把网页界面（公告、登录、活动）放在一个辅助进程里，由它创建一个类名形如 `Qt…ToolSaveBits`、
标题为 `UIPlatform` 的窗口。

勾上「包含工具窗口」只放开这一条过滤。其余不变：不可见窗口、子窗口、零面积窗口依然被拒绝；而且该选项
**默认关闭**，所以默认行为与上游完全一致。

## 兼容性

| 项 | 支持范围 |
|---|---|
| 系统 | Windows 10 2004（build 19041）及以上；**推荐 Windows 11** |
| OBS Studio | **33.0.1**（开发与验证均基于此版本；所用源 API 自 30 起稳定） |
| 渲染器 | Direct3D 11（OBS 在 Windows 上的默认值；不支持 OpenGL） |
| 架构 | x64 |

### 已知限制

- **Windows 10**：系统会给每个被采集窗口画黄色边框（移除它需要仅 Windows 11 提供的 API）。
- **提权应用**：以管理员身份运行的进程，其窗口只有 OBS 也以管理员运行时才能采集。
- **DRM 保护窗口**（`SetWindowDisplayAffinity`）抓到的是黑帧——所有采集工具都一样。
- **UWP 应用**由 `ApplicationFrameHost.exe` 承载，请选该进程。
- 同时采集的窗口上限为 32 个。
- **工具窗口可能带来意外**:打开该选项并选中整个游戏进程时，游戏自己的其他工具窗口也会进入候选。
  若出现不该有的窗口，用 `exe|标题` 收窄。
- **音频按进程采集**：同一进程的多个窗口无法分开，`exe|标题` 的标题过滤对音频无效。

## 安装

从 [Releases](https://github.com/Arcane8369/obs-selective-fullscreen-plus/releases) 下载压缩包——当前发布的是
**不稳定版（pre-release）**——解压到 OBS 的插件搜索路径，然后重启 OBS：

```
C:\ProgramData\obs-studio\plugins\
└── obs-selective-fullscreen-plus\
    ├── bin\64bit\obs-selective-fullscreen-plus.dll
    └── data\locale\{en-US,zh-CN}.ini
```

`bin\64bit\` 是 OBS 官方插件包的经典布局，loader 优先在这里找 dll，旧版 OBS 也能识别；
只有根目录直接放 dll 的新布局反而是较新版本才支持。

便携版 OBS 使用 `<OBS>\plugins\obs-selective-fullscreen-plus\`，目录结构相同。自己构建时
`cmake --install` 产出的也是同一套布局。

在 **帮助 → 日志文件 → 查看当前日志** 中确认加载成功：

```
[obs-selective-fullscreen-plus] plugin loaded successfully (version 0.3.0)
```

卸载就是删掉那一个目录——没有注册表项、没有服务、没有驱动。

## 使用与配置

添加 **来源 → + → 选择性全屏+**，然后配置：

| 选项 | 默认 | 说明 |
|---|---|---|
| **显示器** | 主显示器 | 要映射的显示设备。源的尺寸就是该显示器的分辨率，只有与其相交的窗口会被绘制。显示器按稳定设备 ID 记录，重新排列显示器后选择仍然有效。 |
| **应用程序** | *空* | 可编辑列表，每行一个可执行文件名（如 `notepad.exe`），不区分大小写。程序没在运行时条目也会保留，启动瞬间窗口即出现。在名称后追加 `\|文本` 可只采集**标题**包含该文本的窗口，如 `chrome.exe\|我的直播`。 |
| **添加正在运行的应用** | — | 列出当前拥有可见窗口的进程，选中即追加到上面的列表。 |
| **包含工具窗口** | **关** | （*新增*）同时匹配带有 `WS_EX_TOOLWINDOW` 的顶层窗口。切换该开关时上面的下拉会立即重新填充，只拥有这类窗口的进程无需重开属性页即可选中。 |
| **匹配完整可执行文件路径** | 关 | 条目需填写完整路径而非文件名。含 `\` 的条目始终按路径比较。 |
| **采集光标** | 开 | 光标位于选中窗口上时一并采集。 |
| **源隐藏时暂停采集** | 开 | 源不在任何地方显示时，关闭采集会话与窗口扫描。 |
| **布局适配画布（保持窗口像素大小）** | 关 | 让源按画布尺寸上报，并按比例重映射窗口位置，同时保持原始像素大小。开启后显示下面三项。 |
| **缩小超出画布的窗口** | 开 | 上述模式下：超大窗口按比例缩小而非裁掉。 |
| **目标宽度 / 高度** | 0（自动） | 上述模式下：映射所用的画布尺寸，`0` = OBS 基础分辨率。 |
| **采集音频** | **关** | （*新增*）采集选中应用的声音。Windows 只提供进程回环，粒度是**应用**而非窗口：同一进程的所有窗口共用一条音频流。 |
| **音频来源** | 全部选中应用 | （*新增*）`全部选中应用` / `仅下列应用` / `除下列应用外的全部选中应用`，三种范围配合下面的列表表达「哪些应用出声」。 |
| **音频应用** | *空* | （*新增*）每行一个应用，语法同上。**`\|标题` 在这里会被忽略**——音频按进程采集，滤不掉单个窗口。 |
| **添加正在运行的应用** | — | （*新增*）列出当前拥有可见窗口的进程，选中即追加到上面的音频列表。 |
| **从上面的列表复制应用** | — | （*新增*）一键把应用列表填进音频列表，再删掉不想出声的行。 |

### 示例：游戏 + 它的网页界面

```
endfield.exe                    → 游戏本体
platformprocess.exe|UIPlatform  → 它的网页界面（公告 / 登录 / 活动）
```

打开「包含工具窗口」后，这层界面会落在它在桌面上的真实位置——正好压在游戏窗口之上、z 序正确。
也就是说**一个源**就得到「游戏 + 界面」，桌面其余部分全透明。不需要手动对位，也不需要第二个源去对齐。

**提示**：在这个源后面放一个「颜色源」，就能直观确认透明度。

## 从源码构建

构建是 **out-of-tree** 的：直接链接你已安装的 OBS，不需要下载任何依赖包。

### 环境要求

- **Visual Studio 2022 或更新版本**，勾选「使用 C++ 的桌面开发」
- **CMake ≥ 3.28**
- **Windows SDK**，需包含 C++/WinRT 头文件（`cppwinrt\winrt\base.h`），如 10.0.26100
- **已安装 OBS Studio 33.0.1**——用它自带的 `obs.dll` 生成导入库
- **OBS Studio 33.0.1 源码**——提供 libobs 头文件，版本必须与已安装的 OBS 一致：

```powershell
git clone --depth 1 --branch 33.0.1 https://github.com/obsproject/obs-studio.git _deps/obs-studio-33.0.1
```

### 构建步骤

```powershell
git clone https://github.com/Arcane8369/obs-selective-fullscreen-plus.git
cd obs-selective-fullscreen

cmake --preset release                # 从 obs.dll 生成 obs.lib
cmake --build build/release --config Release
cmake --install build/release --config Release --prefix "C:/ProgramData"
```

OBS 或源码在别处时显式指定：

```powershell
cmake --preset release -DOBS_INSTALL_DIR="D:/.../OBS Studio" -DOBS_SOURCE_DIR="D:/.../obs-studio-33.0.1"
```

`cmake/FindOBS.cmake` 依次查找环境变量 `OBS_SOURCE_DIR`、`_deps/`、同级项目目录。
导入库由 `tools/gen-import-lib.ps1` 从 `dumpbin /exports obs.dll` 现场生成——OBS 安装包不含 `.lib`。

打包发布用：

```powershell
powershell -ExecutionPolicy Bypass -File tools/package-release.ps1 -Version 0.3.0-unstable.2
```

产物在 `release/`，解压即得到上面那套 `bin\64bit` + `data\locale` 结构。

插件使用 **静态 CRT（`/MT`）** 链接，因此不依赖特定版本的 `vcruntime140.dll`。

### 测试工具

以下工具都不需要 OBS，也不需要游戏：

```powershell
cmake --build build/release --config Release --target enum-test
cmake --build build/release --config Release --target tool-window-fixture
cmake --build build/release --config Release --target window-probe
```

| 工具 | 用途 |
|---|---|
| `enum-test.exe` | 自建一个普通窗口和一个 `WS_EX_TOOLWINDOW` 窗口，断言只有开关会改变匹配结果 |
| `tool-window-fixture.exe` | 承载一个带棋盘图案的真实工具窗口，用于端到端测试 |
| `window-probe.exe "UIPlatform"` | 打印匹配窗口的 HWND / 类名 / 进程 / ExStyle / 矩形 |
| `tests/make-test-scene.py` | 生成便携模式下的测试场景集合 |

## 工作原理

1. 跟踪器每帧枚举顶层窗口（`EnumWindows`，其结果即 z 序），解析窗口所属进程的映像路径
   （`QueryFullProcessImageNameW`，带缓存），保留符合选中条件的窗口。标题不再匹配时，窗口立即从画布消失，
   但其采集会话会保留数秒，标题切回时能瞬间恢复。
2. 每个匹配窗口在 OBS 的 D3D11 设备上建立独立的 `Windows.Graphics.Capture` 会话，帧直接拷进 OBS 纹理——
   即使被遮挡或移出屏幕，窗口仍被完整采集。
3. 渲染时按 DWM 帧位置（`DWMWA_EXTENDED_FRAME_BOUNDS`）自底向上绘制，以预乘 alpha 混合到透明的显示器
   画布上，并裁掉不可见的缩放边框、裁剪到显示器边界。
4. **诊断（新增）**：每个采集会话的首帧会被读回一次并抽样，日志输出
   `first frame: 1921x1081, non-black 74.25%`。它区分了「会话已建立」与「窗口确实在画」——
   DRM 保护或从不重绘的窗口会得到明确标注的全黑结果。

## 项目状态

| 项 | 状态 |
|---|---|
| **`0.3.0-unstable.1`** | ✅ 首个版本（pre-release）：工具窗口支持 |
| **`0.3.0-unstable.2`** | ✅ 按应用采集音频 |
| 工具窗口支持 | ✅ 已实现，并对真实游戏界面窗口验证通过 |
| OBS 33.0.1 构建 | ✅ 已实现（out-of-tree，静态 CRT） |
| 会话首帧诊断 | ✅ 已实现 |
| 中文本地化 | ✅ 已补充 |
| 音频采集（进程回环，按应用开关） | ✅ 已实现，自测抓到真实波形 |
| 长时间稳定性（数小时、句柄/内存增长） | ⬜ 未测 |

音频实现见 [`docs/plan-toolwindow-audio.md`](docs/plan-toolwindow-audio.md) 第十三节：每个选中的**应用**
一个进程回环会话（`INCLUDE_TARGET_PROCESS_TREE`），由单线程排空到各会话的环形缓冲，按 10 ms 节拍
求和后作为一路输出推给 OBS——一个跨多个进程的源，不能让多个线程各自往里写。

## 致谢与来源

本项目是 **[bogenpirat/obs-selective-fullscreen](https://github.com/bogenpirat/obs-selective-fullscreen)**
的改版，原作者为 **Julian**。合成架构、窗口跟踪器与 WGC 采集封装均源自该项目，相关文件保留原始版权头。

本改版新增的部分（工具窗口支持、构建系统、诊断、本地化、音频采集）由 **Arcane** 完成，以相同协议发布。

## 许可证

[GPL-2.0-or-later](LICENSE)，完整文本见 [LICENSE](LICENSE)。本项目是 GPL-2.0 代码的衍生作品，
因此整个插件沿用同一协议。

## 关于 AI 辅助开发

**本改版新增的绝大部分代码由 AI 生成，仓库的提交与审阅同样由 AI 完成，未经人工逐行代码审查。**
真人参与的部分主要是提出需求、做设计决策，以及在真机上验证结果。

README 中凡有实测支撑的结论，原始日志都在 `docs/evidence/` 下，可自行复核。
本项目不对代码质量、兼容性与稳定性作任何保证，使用风险自负。正式直播前请先自行测试。
