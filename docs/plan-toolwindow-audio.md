# 改造方案：放行特殊窗口 + 音频采集

> 基线：`Arcane8369/obs-selective-fullscreen` @ `fb2e532`（fork 自 `bogenpirat/obs-selective-fullscreen`，GPL-2.0）
> 撰写日期：2026-12-05
> 状态：待确认，未开始编码

---

## 一、目标与边界

### 要做

1. **放行 `WS_EX_TOOLWINDOW` 顶层窗口**，使 `UIPlatform` 这类窗口能被选中并参与合成。
2. **音频采集**：采集被选中应用（进程树）的声音，输出到本采集源自身。

### 不做（明确排除，避免范围蔓延）

| 排除项 | 原因 |
|---|---|
| 放行不可见 / 最小化 / 子窗口 / DWM Cloaked 窗口 | 本次只解决 Tool Window，与 AWC 的约定一致 |
| PrintWindow / BitBlt 兜底 | 上游是纯 WGC 架构，加第二后端会动渲染模型 |
| 显示器采集回退 | 与项目原则冲突 |
| 游戏进程注入 / Hook | 与项目原则冲突 |
| 改动渲染、布局、缩放逻辑 | 与本次需求无关，风险大于收益 |

---

## 二、现状：三个决定方案的事实

### 事实 1：Tool Window 只卡在一个函数，采集层不用碰

`src/window-tracker.cpp:61` 的 `window_is_candidate()` 是唯一关口：

```cpp
bool window_is_candidate(HWND hwnd)
{
	if (!IsWindowVisible(hwnd))                    return false;
	if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)  return false;
	if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)  return false;  // ← 唯一阻挡
	if (GetWindowRect 为零面积)                     return false;
	return true;
}
```

调用点只有两处，改一处两边都生效：

- `:191` `WindowTracker::scan()` —— 决定哪些窗口被合成
- `:304` `enumerate_window_executables()` —— 决定"添加正在运行的应用"下拉里有哪些进程

而采集层 `src/wgc-capture.cpp:233` 走的是：

```cpp
interop->CreateForWindow(hwnd, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item));
```

与 AWC 阶段 1 验证程序**完全同一个调用**。该调用对 `UIPlatform`（跨进程 Owner 的 Tool Window）已实测返回 `S_OK`、抓出 1921×1081 真画面。**结论：放行过滤即可出画，WGC 层零改动。**

### 事实 2：本插件的"位置语义"与 AWC 不同，这对我们是好事

AWC 是「只要这一个窗口」，源尺寸 = 窗口尺寸。
本插件是「画布 = 整块显示器，窗口按桌面坐标摆放」。

`UIPlatform` 的 Owner 是 `Endfield.exe` 的 Unity 主窗口，尺寸与游戏窗口几乎重合。放进来后会**正好叠在游戏窗口上方**，按 `EnumWindows` 的 z 序绘制。

这意味着：选中 `Endfield.exe` + `PlatformProcess.exe`，输出就是「游戏画面 + Web UI 层」的正确合成，桌面其余部分全透明——**不需要在 OBS 里手动对位**，这正是 AWC 做不到的。

### 事实 3：音频必须自己实现，且必须自己混音

- 原生方案不可用：`wasapi_process_output_capture` 内部用 `ms_find_window()` 定位窗口，同样过 `check_window_valid()`，对 Tool Window 必然抛 `Failed to find window`。AWC 已实测确认，配置层无解。
- 必须自己混音：本插件的一个源对应**多个应用**。若沿用 AWC「每个会话各线程直接 `obs_source_output_audio`」的写法，N 个线程会把各自的包交错写进同一个源，帧序与时间戳全乱，OBS 侧表现为爆音/断续。

---

## 三、改动清单

| 文件 | 改动 | 规模 |
|---|---|---|
| `src/window-tracker.h` | `set_allow_tool_windows(bool)`；`enumerate_window_executables(bool)` | 小 |
| `src/window-tracker.cpp` | `window_is_candidate(hwnd, allow_tool)`；`scan()` 传参 | 小 |
| `src/audio-mixer.h` / `.cpp`（新增） | 多会话进程回环 + 混音输出 | **主要工作量** |
| `src/composite-source.cpp` | 新增设置项 2 个；`output_flags` 加 `OBS_SOURCE_AUDIO`；tick 同步会话；destroy 收尾 | 中 |
| `data/locale/en-US.ini` | 新增 4 条文本 | 小 |
| `data/locale/zh-CN.ini`（新增） | 上游只带 en-US，补中文 | 小 |
| `CMakeLists.txt` | 加入 `audio-mixer.cpp`；链接 `mmdevapi` `propsys` `ole32` | 小 |
| `buildspec.json` | `author` / `website` / `version` 改为本项目 | 小 |
| `README.md` | 增「与上游的差异」一节，注明 GPL-2.0 与原作者署名 | 小 |

---

## 四、特殊窗口放行：设计

### 逻辑

```cpp
bool window_is_candidate(HWND hwnd, bool allow_tool_windows)
{
	if (!IsWindowVisible(hwnd)) return false;
	if (style & WS_CHILD)       return false;
	if (!allow_tool_windows && (ex_style & WS_EX_TOOLWINDOW)) return false;
	if (rect 为零面积)          return false;
	return true;
}
```

**只放开 TOOLWINDOW 一项**，其余三条保持不变：不可见窗口、子窗口、零面积窗口仍然拒绝。这是刻意收窄——放行不可见窗口会让合成器画出本不该出现的东西，且没有实际收益。

### 两个开关共享同一份设置

`scan()` 与 `enumerate_window_executables()` 都吃 `allow_tool_windows`。好处是：打开开关后，`PlatformProcess.exe` 会同时出现在「添加正在运行的应用」下拉里，用户不必手打进程名。

### 默认关闭

`obs_data_set_default_bool(settings, "allow_tool_windows", false)` —— 与上游行为完全一致，不改变现有用户的任何表现。只有显式打开才有区别。

### 已知副作用（需在文档写清）

打开开关且选中 `Endfield.exe` 时，`Endfield.exe` 自己的其他工具窗口也会被纳入合成。若出现不应出现的窗口：

- 用既有的 `exe|标题子串` 语法收窄，例如 `Endfield.exe|终末地`
- 零面积窗口已被 `GetWindowRect` 检查挡掉，不会画出一堆不可见的空窗口

> 若要按规则粒度控制（某条规则允许工具窗口、另一条不允许），需要给 `editable_list` 引入新的字符串语法。本次不做，列为 v2。

---

## 五、音频：设计

### 为什么不能照搬 AWC

AWC 是一个源对应**一个** PID，单线程 → 单 `obs_source_output_audio`，天然有序。
本插件是一个源对应**多个** PID，必须把 N 条流合成一条再输出。

### 架构

```
  [pid A] ──IAudioClient(进程回环)──┐
  [pid B] ──IAudioClient(进程回环)──┼─→ 采集线程（单线程，多 client 轮询）
  [pid C] ──IAudioClient(进程回环)──┘
                                        │ 解包 → float32 交错
                                        ▼
                              per-session 环形缓冲（每会话独立）
                                        │
                                        ▼
                        混音器：按 10ms 节拍取 frames_due，逐样本求和
                                        │
                                        ▼
                        obs_source_output_audio(composite_source, ...)
```

### 关键设计点

| # | 决策 | 理由 |
|---|---|---|
| 1 | **单线程 + `WaitForMultipleObjects` 轮询 N 个事件**，不用一线程一会话 | 线程数可控；混音天然串行，不会交错 |
| 2 | 会话上限 **8** | 一个合成器通常选 1~3 个应用；8 足够且不会拖慢混音 |
| 3 | 每会话独立环形缓冲，容量 500ms，溢出丢最旧 | 某个会话卡顿时不至于拖住整体 |
| 4 | 混音节拍 **10ms**（48kHz → 480 帧/次） | 延迟低且调用次数可控；不放在 `video_tick`（60fps = 750 帧/次，太粗） |
| 5 | 时间戳用 `os_gettime_ns()`，不用 WASAPI 的 QPC | 多会话 QPC 基准不同，混后会跳；单调时钟保证帧序连续 |
| 6 | 某会话无数据 → 该段贡献静音，**照常输出** | 保持时钟连续；否则 OBS 会插入静音导致错位 |
| 7 | 求和后**不做归一化** | 与 OBS 混音器口径一致；超 1.0 由输出级处理 |
| 8 | 输出格式取 `obs_get_audio_info()`（speakers / rate） | 与 OBS 工程设置一致，不需要重采样（AWC 已验证） |

### 会话生命周期

| 事件 | 处理 |
|---|---|
| 源创建 / 规则变更 | 重算 PID 集合 → 增删会话 |
| 新进程出现 | 该 PID 尚无会话 → 新建 |
| 进程退出 | 会话激活失败或读到进程已死 → 关闭，等待其再次出现 |
| 窗口关闭但进程存活 | 会话**保留**（音频不应因窗口隐藏而中断） |
| 源隐藏 + `pause_when_hidden` | 关闭全部会话（与视频行为对齐） |
| 源销毁 | 停线程、关 client、释放 |

PID 来源：**已匹配窗口所属进程**（`tracker` 已经解析出 pid），去重后作为会话集合。
这样语义与原生窗口采集一致：采的是「窗口所属进程及其子进程树」，不是「窗口的声音」。

### 目标格式

```cpp
struct obs_audio_info oai;
obs_get_audio_info(&oai);
// 通道数 / 采样率 / channel mask 换算逻辑直接复用 AWC 已验证的版本
```

源标志需追加：

```cpp
info.output_flags |= OBS_SOURCE_AUDIO;
```

> 已核实 `libobs/obs-source.c:382`：无 `OBS_SOURCE_AUDIO` 标志时，音频不会被送入混音器。

---

## 六、属性面板变更

在现有顺序基础上插入两项：

```
显示器
应用列表（可编辑）
添加正在运行的应用            ← 现在会包含 Tool Window 的进程
允许工具窗口                   ← 新增，默认关
采集光标
源隐藏时暂停采集
适配画布布局（缩放）
  ├ 超大窗口缩小
  ├ 目标宽度 / 高度
捕获音频                       ← 新增，默认关
```

两项都写日志，便于排查：

```
[selective-fullscreen] 工具窗口: 允许
[selective-fullscreen] 音频会话: pid=22228 (Endfield.exe)
```

---

## 七、构建方案

**改用 AWC 已验证的 out-of-tree 方式，替换上游的 `find_package(libobs)` + bootstrap。**

| 项 | 做法 |
|---|---|
| 头文件 | 本地 `obs-studio` 33.0.1 源码树 |
| 导入库 | `dumpbin /exports obs.dll` → 生成 `obs.lib`（本机已验证 1781 符号） |
| CRT | 静态 `/MT`，避免与 OBS 自带运行时冲突 |
| 编码 | `/utf-8`（源码含中文注释时必需） |
| 输出 | `C:\ProgramData\obs-studio\plugins\<插件名>\` |
| 不采用上游方式的原因 | bootstrap 会按 `buildspec.json` 下载 31.1.1 的 obs-deps + 源码（数百 MB），且版本与目标环境不一致 |

需要保留上游的 `plugin-support.h` 生成机制（`PLUGIN_NAME` / `PLUGIN_VERSION`），在新 CMake 里用 `configure_file` 复刻即可。

---

## 八、验证矩阵

| # | 场景 | 判据 |
|---|---|---|
| V1 | 开关关闭，选普通窗口（如记事本） | 与上游行为一致，画面/尺寸不变 |
| V2 | 开关打开，检查下拉列表 | 出现 `platformprocess.exe` |
| V3 | 选中 `PlatformProcess.exe`，游戏内打开公告页 | 画面出现 Web UI，位置与桌面一致 |
| V4 | 选中 `Endfield.exe` + `PlatformProcess.exe` | 游戏与 Web UI 正确分层，无错序 |
| V5 | 音频（Endfield） | 日志出现会话建立 + 非零峰值 |
| V6 | 音频（PlatformProcess） | 会话建立但恒静音（预期，该进程不发声） |
| V7 | 双规则音频 | 混音后游戏声音正常，无爆音/断续 |
| V8 | 关闭游戏窗口再打开 | 会话自动重建，无需手动刷新 |
| V9 | 勾选 `pause_when_hidden` 后隐藏源 | 视频与音频同时停止，恢复后自动重建 |
| V10 | 连续 10 分钟运行 | 句柄数、内存、会话数无单调增长 |

---

## 九、实施顺序

| 阶段 | 内容 | 可验证点 |
|---|---|---|
| **P1** | 枚举放行 + 属性开关 + 日志 | 在 OBS 里立刻看到 `UIPlatform` 出画（V1~V4） |
| **P2** | 构建迁移到 33.0.1（out-of-tree） | 能稳定产出 DLL 并装进 ProgramData |
| **P3** | 音频引擎（多会话 + 混音，独立可测） | 结构体自测：两路正弦相加是否正确 |
| **P4** | 音频接入源 + 诊断日志 | V5~V9 |
| **P5** | 文档、版本号、打包 | V10 与发布准备 |

P1 与 P2 可并行；P3 不依赖 OBS 之外的任何东西，可以先用独立小测试验证混音数学。

---

## 十、需要拍板的四件事（已于 2026-12-05 确认）

**确认结果：**

| 决策 | 结果 |
|---|---|
| 源 id | **改**：`selective_fullscreen` → `selective_fullscreen_plus` |
| 插件包名 | 同步改为 `obs-selective-fullscreen-plus`，使其可与原版共存 |
| 音频默认 | **关** |
| 音频范围 | **所有被选中应用**，混成一路 |
| `buildspec.json` 作者/网站 | 改成本项目，源码文件头保留原作者署名并追加 `Modified by` |

以下为决策依据原文。

1. **源 id 是否改**
   现为 `selective_fullscreen`。若与原版同时安装，后加载者注册被拒（`obs-module.c:1052`），源直接不出现。
   - 改：可共存，但用原版建过的场景会失效
   - 不改：二者只能装一个
   *建议改*，因为这是独立改版，不应与原版争同一个 id。

2. **音频默认开还是关**
   原生窗口采集默认关。*建议关*，与原生一致，避免用户没预期就有声音。

3. **音频范围**
   - 方案 A：所有被选中应用的音频都采（*建议*，语义直观）
   - 方案 B：再加一个下拉，指定只采某一个应用的音频（多一个设置项）

4. **是否现在就改 `buildspec.json` 的作者/网站**
   GPL-2.0 要求保留原作者署名与许可证，但发布信息应属于你。
   *建议*：`author` 写你，源码文件头保留 Julian 的版权并追加一行 `Modified by ...`。

---

## 十一、P1 实施结果（2026-12-05）

代码已按本方案完成 P1、P2 两项，并通过独立自测与 OBS 实测。

### 改动

| 文件 | 内容 |
|---|---|
| `src/window-tracker.h` / `.cpp` | `window_is_candidate(hwnd, allow_tool_windows)`；`set_allow_tool_windows()`；`enumerate_window_executables(bool)` |
| `src/composite-source.cpp` | 新增设置 `allow_tool_windows`（默认关）；tick 下发给 tracker；切换时写日志；`add_process` 下拉随开关重新填充；采集建立成功时写日志；源 id 改为 `selective_fullscreen_plus` |
| `data/locale/en-US.ini` | 新增 `AllowToolWindows` 与其说明；显示名改为 `Selective Fullscreen+` |
| `data/locale/zh-CN.ini` | 新增，全量中文 |
| `CMakeLists.txt` | 改为 out-of-tree：`find_package(OBS)` + 静态 CRT + 插件包安装布局 |
| `cmake/FindOBS.cmake`、`tools/gen-import-lib.ps1`、`include/obsconfig.h` | 从 AWC 项目移植（同一套已验证机制） |
| `tests/enum-test.cpp` | 新增：自建工具窗口断言过滤行为 |
| `tests/tool-window-fixture.cpp` | 新增：真实工具窗口宿主，用于端到端验证 |
| `tests/make-test-scene.py` | 新增：生成便携测试场景 |

### 自测结果

```
=== 1. scan() with rule enum-test.exe ===
  allow_tool_windows = 0 : 1 window(s)
  allow_tool_windows = 1 : 2 window(s)
  tool window rejected while off : yes
  tool window accepted while on  : yes
=== 2. enumerate_window_executables() ===
  off : 10 process(es)
  on  : 13 process(es)
=== 3. desktop snapshot ===
  visible top-level tool windows now: 20
RESULT: PASS
```

关闭时 1 个窗口、打开时 2 个：只多出那个工具窗口，普通窗口行为不变。下拉进程从 10 变 13，说明"只拥有工具窗口的进程"也能被选中。

### OBS 实测结果

便携模式，目标为 `tool-window-fixture.exe` 创建的 `WS_EX_TOOLWINDOW` 窗口（`0x171C96`）：

```
21:39:43.791: [obs-selective-fullscreen-plus] plugin loaded successfully (version 0.3.0)
21:39:44.003: [obs-selective-fullscreen-plus] include tool windows: on
21:39:44.277: [obs-selective-fullscreen-plus] capture started for window 0000000000171C96
```

链路完整：设置经 OBS 传到 tracker，WGC 对真实工具窗口建立了会话。
原始日志存于 `docs/evidence/p1-toolwindow-*.log`。

### 真窗口验证（终末地 UIPlatform，2026-12-05 22:01）

目标窗口：

```
hwnd    : 0x002A095E
class   : Qt5158QWindowToolSaveBits
process : PlatformProcess.exe (pid=49864)
exstyle : 0x00080080   tool_window=yes
rect    : 523,197 1537x865
```

便携模式 + 规则 `platformprocess.exe|UIPlatform` + 允许工具窗口：

```
22:01:06.198: [obs-selective-fullscreen-plus] plugin loaded successfully (version 0.3.0)
22:01:06.497: [obs-selective-fullscreen-plus] include tool windows: on
22:01:06.864: [obs-selective-fullscreen-plus] capture started for window 00000000002A095E
22:01:06.873: [obs-selective-fullscreen-plus] first frame: 1921x1081, non-black 74.25%
```

`first frame` 一行由 `probe_first_frame()` 产出：一次性把首帧纹理读回 CPU，每隔 8 像素抽样统计非黑比例。它区分了「会话建立」与「真的在出画面」——**74.25% 说明抓到了真实内容，不是黑帧**。

这个数字与 AWC 项目阶段 1 独立 WGC 测试得到的 73.54% 几乎一致，而两者是完全独立的代码路径，可交叉印证。

日志存于 `docs/evidence/p1-uiplatform-real-*.log`。

**尚未验证**：画布上的合成位置与 z 序（需要肉眼确认，见 V4）。

### 构建产物

```
obs-selective-fullscreen-plus.dll   277,504 B
依赖: obs.dll / d3d11 / dwmapi / ole32 / user32 / oleaut32 / api-ms-win-*
导出: 7 个 obs_module_* 符号
```

无 `vcruntime140.dll` 依赖，`/MT` 静态 CRT 生效。

---

## 十二、风险

| 风险 | 影响 | 缓解 |
|---|---|---|
| 上游用 `OBS_SOURCE_DO_NOT_DUPLICATE`，源无法复制 | 无法同时放「只含游戏」和「含游戏+UI」两份 | 本次不改；确有需要再放开 |
| 混音多路进程回环可能有轻微时钟漂移 | 长时间运行后累积错位 | 每会话缓冲上限 500ms + 溢出丢最旧，可吸收 |
| 放行工具窗口后选中游戏主进程可能带出多余窗口 | 画面出现不该有的层 | 默认关；用 `exe|标题` 收窄；文档说明 |
| 32 会话上限（`MAX_CAPTURES`） | 选 `chrome.exe` 这类多窗口应用时容易顶满 | 本次不改，观察是否需要提高 |
| 静态 CRT 与上游构建方式不同 | 与上游 CI 产物不可直接对比 | 只影响构建，不影响行为 |

---

## 十三、P3 音频实现设计：按应用可控（2026-12-06）

> 修正第九节「音频范围 = 所有被选中应用，混成一路」的结论。用户需要**逐应用开关**，
> 因为同一场直播里游戏要出声、浏览器放的音乐不要出声。

### 13.1 先划清粒度：Windows 只给到「进程」

这一点决定了 UI 用什么词、能做到什么程度，必须先说清：

| 想要 | 能不能 | 说明 |
|---|---|---|
| 采某个**进程**的声音 | ✅ | WASAPI 进程回环（`VAD\Process_Loopback`），Win10 2004+ |
| 采某进程**及其子进程** | ✅ | `PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE`，默认就用这个 |
| 采某个**窗口**的声音 | ❌ | 系统没有这条路。同一进程的两个窗口声音无法分离 |
| 只采浏览器某个 tab | ❌ | tab 是独立进程，但它们同属一个进程树，会一起被采 |

所以属性面板与文档一律写「应用（application）」，不写「窗口」。
选了 `chrome.exe` 就是「所有 Chrome 进程的声音」，哪怕三个窗口开着不同视频。

### 13.2 属性模型

```
显示器
应用程序（可编辑列表）
添加正在运行的应用
包含工具窗口
采集光标
源隐藏时暂停采集
布局适配画布（缩放）
  ├ 超大窗口缩小
  └ 目标宽度 / 高度
────────────────────────────────
采集音频                    bool，默认关          ← 新
音频范围                    enum                 ← 新
  ├ 全部选中应用（默认）
  ├ 仅下列应用
  └ 除下列应用
音频应用列表                editable_list        ← 新，仅后两项显示
添加正在运行的应用          list                 ← 新，与上面的下拉同源，选中即追加
  [把上面应用列表中的程序加进来]   button         ← 新，一键填充
```

**为什么不是每行一个复选框。** libobs 的属性系统只有
`add_bool` / `add_list` / `add_editable_list` / `add_text` / `add_button` 这几种固定控件，
`editable_list` 就是一组纯文本框，**没有行内控件的入口**；而且 `get_properties` 只在打开
属性对话框时生成一次，用户点「+」加一行时也没法重建控件挂上去。想在每行后面挂勾选框，
只能去做 Qt 前端插件，不在本插件的范围内。

「范围 + 列表」这个组合实现了同样的自由度，且两种常见意图都只需改一行：

| 意图 | 操作 |
|---|---|
| 全都采（默认） | 打开「采集音频」即可，不用碰列表 |
| 只采游戏 | 范围 = 仅下列，列表写 `Endfield.exe` |
| 除了浏览器都采 | 范围 = 除下列，列表写 `chrome.exe` |

备选的「行内语法」（`!chrome.exe` 表示这一条不采音频）代码更少、改一行就行，
但**看不见**——用户得先去读文档才知道有这个语法，跟「勾选」的心理模型差得远。
列为 v2 备选，本版不做。

### 13.3 规则解析

- 音频侧复用 `parse_rules()` 的解析结果（`FilterRule{exe, title, full_path}`）。
- **`|标题` 部分在音频侧被忽略**：进程粒度下，`chrome.exe|直播` 与 `chrome.exe` 采到的声音
  完全一样。解析时剥掉 title 并在日志里说一次，避免用户以为自己过滤成功了。
- `匹配完整可执行文件路径` 对音频同样生效。

### 13.4 PID 从哪来：不用 tracker 的窗口 PID

上游 tracker 已经能给出「匹配窗口所属的 PID」，看起来直接拿来做音频最省事，
但它是错的：

- 窗口最小化 → `drawable=false`，但 PID 还在；窗口关掉 → PID 从集合里消失。音频跟着窗口抖动。
- 换场景、切分辨率、游戏重开窗口时，PID 集合会瞬变，混音器被反复拆建，听感上是断音。
- 用户加了 `Endfield.exe` 却还没开窗口时，应该开播就有声音，而不是等窗口出现。

**改为按可执行文件解析进程**：

```
Toolhelp32 快照枚举所有进程
    → 取 image path（QueryFullProcessImageNameW，失败则跳过：受保护进程）
    → 按规则匹配（名字或全路径，大小写不敏感）
    → 得到命中 PID 集合
    → 归约成「根 PID」：父链上已有命中 PID 的，跳过（INCLUDE_TREE 已覆盖）
```

归约很关键：`chrome.exe` 的主进程 + 十几个 renderer 都会同名命中，
不归约就会对同一个进程树开十几个会话，声音被重复叠加十几遍。

**刷新节拍**：每 2 秒快照一次；属性变更立即快照。进程退出（会话读到
`AUDCLNT_E_DEVICE_INVALIDATED` 或 PID 已死）立刻拆会话，不等下一轮。

### 13.5 会话与混音

沿用第五节 8 条决策，补充按应用后的细节：

| # | 决策 | 理由 |
|---|---|---|
| 1 | 每根 PID 一个 `IAudioClient`，`INCLUDE_TARGET_PROCESS_TREE` | 与原生「窗口采集」语义对齐，也会带上游戏的子进程 |
| 2 | 会话上限 **8**（根 PID 数），超出按列表顺序截断并警告 | 一个合成器通常 1~3 个应用；8 够用且混音成本可控 |
| 3 | **一个源一条音频线程**，`WaitForSingleObject(stop, 10ms)` 驱动 | 不搞每会话线程；10ms 定时器同时充当混音节拍，省掉复杂的事件集合管理 |
| 4 | 每次醒来 drain 所有会话的 `IAudioCaptureClient` → 各自环形缓冲 | 拉取与混音解耦，某路卡顿不会阻塞其它路 |
| 5 | 每会话环形缓冲 500ms，溢出丢最旧 | 吸收进程启动抖动与短时停顿 |
| 6 | 混音节拍 480 帧（48kHz 下 10ms） | 延迟低；不要挂在 `video_tick`（60fps=750 帧/次，太粗） |
| 7 | 某路取帧不足 → 补零；仍照常输出 | 保持时钟连续，否则 OBS 侧会插静音导致错位 |
| 8 | 求和**不归一化**，超出 ±1.0 交给输出级 | 与 OBS 混音器口径一致，归一化会让多路时音量反而变小 |
| 9 | 输出格式取 `obs_get_audio_info()`，以它作为 `Initialize()` 的目标格式 | 共享模式下 WASAPI 引擎负责重采样，不需要自己写 resampler（AWC 已验证） |
| 10 | 时间戳用 `os_gettime_ns()`，不用 WASAPI 的 QPC | 多会话 QPC 基准不同，混后时间戳会跳 |
| 11 | 激活失败（受保护进程 / 无设备）标记 failed，**30s 后重试** | 避免每 2 秒一次的无用激活刷日志 |

### 13.6 生命周期

| 事件 | 处理 |
|---|---|
| 打开「采集音频」/ 改规则 / 改范围 | 立即快照 PID → 增删会话 |
| 应用新启动 | 2s 内下一轮快照发现 → 建会话 |
| 进程退出 | 读到无效化或 PID 消失 → 拆会话，等它再次出现 |
| 窗口关闭 / 最小化，进程还在 | 会话**不动**（这正是不用窗口 PID 的原因） |
| 源隐藏 + `源隐藏时暂停采集` | 停音频线程，与视频行为一致 |
| 源销毁 | 停线程 → 关所有 client → 释放缓冲 |
| 关闭「采集音频」 | 同上，但保留设置值 |

### 13.7 诊断日志

按应用之后，「没声音」的排查路径会变长，因此每层都要能看见：

```
[selective-fullscreen-plus] audio: enabled, mode=all, 3 app(s)
[selective-fullscreen-plus] audio: rules -> endfield.exe, chrome.exe, potplayer.exe
[selective-fullscreen-plus] audio session: pid=22228 endfield.exe (tree)
[selective-fullscreen-plus] audio session: pid=9104 chrome.exe (root of 14)
[selective-fullscreen-plus] audio: session pid=22228 first signal, peak=0.031
[selective-fullscreen-plus] audio: skipping endfield.exe|终末地 -> title filter ignored for audio
```

峰值是有用的：AWC 实测里 `PlatformProcess.exe` 的 Web UI 进程**根本不发声**，
峰值恒 0 与「插件坏了」在日志里长得一模一样，只有峰值能区分。

### 13.8 改动清单

| 文件 | 改动 | 规模 |
|---|---|---|
| `src/audio-mixer.h` / `.cpp`（新增） | 进程快照 + 多会话 + 混音线程 | **主体，~700 行** |
| `src/process-audio.h` / `.cpp`（新增） | 单会话进程回环封装（从 `awc-audio.cpp` 移植） | 中，~450 行 |
| `src/composite-source.cpp` | 3 个新设置项 + 按钮回调 + `OBS_SOURCE_AUDIO` + 启停接线 | 中 |
| `src/window-tracker.*` | 只用 `parse_rules`，理论上零改动 | 无 |
| `data/locale/{en-US,zh-CN}.ini` | 新增 8~10 条 | 小 |
| `CMakeLists.txt` | 加源文件；链 `mmdevapi avrt ole32` | 小 |
| `tests/audio-mixer-test.cpp`（新增） | 混音数学自测：两路正弦相加、欠载补零、溢出丢最旧 | 中 |

### 13.9 验证矩阵（接第五节 V1~V10）

| # | 场景 | 判据 |
|---|---|---|
| V5 | 开音频，选 `Endfield.exe` | 游戏声进直播，峰值 > 0 |
| V6 | 选 `PlatformProcess.exe` | 会话建立、峰值恒 0（该进程不发声，属预期） |
| V7 | 双应用同时出声 | 混音后两路都能听见，无爆音/断续 |
| V11 | 范围=除下列，列表写 `chrome.exe` | Chrome 静音，其它应用正常 |
| V12 | 范围=仅下列，列表写 `Endfield.exe` | 只有游戏有声音 |
| V13 | 游戏关窗口再开 | 音频不断（进程还在）；进程重启后 2s 内恢复 |
| V14 | 开 `chrome.exe`（多进程） | 只建 1 个根会话，声音不重复叠加 |
| V15 | 隐藏源（开 pause_when_hidden） | 视频与音频同时停，恢复后自动重建 |
| V16 | 连续 10 分钟 | 句柄/内存/会话数无单调增长 |

### 13.10 实施结果（2026-12-06）

代码已按本节完成，构建通过，两个独立自测均 PASS。

**新增文件**

| 文件 | 内容 |
|---|---|
| `src/audio-targets.h/.cpp` | 纯 Win32：Toolhelp 快照 → image path → 规则匹配 → 根 PID 归约，不依赖 OBS |
| `src/process-audio.h/.cpp` | WASAPI 进程回环，**拉取式**会话 + 非阻塞状态机（Idle/Activating/Running/Failed）+ 500 ms 环形缓冲 |
| `src/audio-mixer.h/.cpp` | 一条混音线程：2 s 快照、10 ms 节拍、逐样本求和、`obs_source_output_audio` |
| `tests/audio-targets-test.cpp` | 解析层自测（不依赖 OBS / WASAPI） |
| `tests/audio-loopback-test.cpp` | 进程回环自测（写一个轻 WAV 交给系统播放器，按 PID 回采） |

**关键实现选择**

| # | 选择 | 说明 |
|---|---|---|
| 1 | 会话**没有自己的线程** | 激活是异步的，但用完成事件 + 状态机轮询代替阻塞等待，混音线程永远不会卡在 `ActivateAudioInterfaceAsync` 上 |
| 2 | 混音线程 10 ms 一块、固定 480 帧（48 kHz） | 睡过头超过 5 块就重新对齐，不补发积压 |
| 3 | 会话失败 30 s 才重试，日志只刷前 3 次 | 受保护进程 / 无设备的情况不会变成日志洪水 |
| 4 | 输出 `AUDIO_FORMAT_FLOAT`（交错） | 直接复用 WASAPI 的布局，省掉一次去交错；AWC 已验证这条路 |
| 5 | `OBS_SOURCE_AUDIO` 加在 `output_flags` 上 | 不加这个标志时 libobs 根本不会把音频送进混音器（`obs-source.c:382`） |

**自测 1：解析层**

```
self: audio-targets-test.exe (pid 41308)
=== 1. 同名父子进程 ===
  raw=2 roots=1
  raw hits == 2 (self + child)                   ok
  roots == 1 after parent-chain reduction        ok
  root is this process                           ok
=== 2. exclude 生效 ===   exclude removes every hit   ok
=== 3. include 为空 ===   empty include captures nothing   ok
=== 4. 名字不存在 ===     unknown exe matches nothing      ok
=== 5. 大小写不敏感 ===   upper-case exe name still matches ok
RESULT: PASS
```

「自己派生自己」造出了确定的同名父子进程：未归约时 2 个命中，归约后只剩父进程——
这正是 `chrome.exe` 那类多进程应用不会被重复叠加的原因。

**自测 2：进程回环**

```
info: audio: session pid=1488 is up (48000 Hz, 2 ch, tree mode)
pid=1488 start=yes
state=running running=yes frames_read=115680 wasapi_frames=115680 peak=0.0081
RESULT: PASS
```

约 2 秒读到 115,680 帧、峰值非零，说明激活、`GetBuffer`、环形缓冲整条链路都在工作。
（测试音是振幅 0.05 的 440 Hz 正弦，采到 0.0081 是因为经过了系统音量衰减。）

**尚未验证**：多会话混音的听感、按应用开关的实际效果、与游戏的组合——
这些需要在 OBS 里用真实游戏确认（V5~V7、V11~V16）。

---

## 十四、v0.5 候选：行级开关、类名/标题细分、每应用子属性

用户提出的三个方向，按可行性排一下。

### 14.1 「取消勾选」这件事受限于 libobs 的属性系统

必须先说清能做什么、不能做什么：

| 想要的 | 可行性 | 原因 |
|---|---|---|
| 每行一个复选框（就地勾选/取消） | ❌ | `editable_list` 只有纯文本框，没有行内控件入口 |
| 双击某行打开「该应用的属性」子对话框 | ❌ | 源插件只能返回 `obs_properties_t`，没法弹自己的对话框；要做得链接 Qt 写前端插件，等于放弃「单 dll 免依赖」 |
| 一个「禁用的应用」列表（勾选变填写） | ✅ | 与本版音频的 exclude 完全同构，已有现成实现 |
| 按当前列表**动态生成**一组复选框 | ⚠️ | 可以在 `get_properties` 时按列表内容逐个 `add_bool`，但只在**打开属性页那一刻**生成一次；用户点「+」新增一行后，要关掉重开属性页才会出现对应的勾选框 |

所以有两个可选方向：

- **A（推荐）禁用列表**：`应用列表` 保持不变，另加一个「暂停采集的应用」可编辑列表，语义 = 既不出画面也不出声音；
  加一个跟音频区一样的「添加正在运行的应用」下拉。实现代价最小，且与音频的 `除下列` 共用过滤逻辑。
- **B（更接近原意）动态复选框**：属性页里在列表下方生成 `☑ endfield.exe` / `☑ chrome.exe` 若干行，
  取消勾选即暂停。代价是要用「列表内容」做属性名（`enabled:<hash>`），改名或删行会留下孤儿键；
  且新增行必须重开属性页才可见。体验上比 A 好，但坑也更多。

### 14.2 类名 + 标题细分

现有语法只有 `exe|标题`。建议扩展成三段式：

```
endfield.exe                       # 该应用所有窗口
endfield.exe|终末地                 # 标题包含「终末地」
endfield.exe|Qt5158QWindowToolSaveBits|UIPlatform   # 类名 + 标题同时限定
```

解析规则：按 `|` 切成 1~3 段，第 2 段若与本进程任一窗口的类名匹配则视为类名，否则视为标题——
这种「猜」会让用户困惑，**不如固定顺序**：`exe|类名|标题`，留空段表示不限制，例如
`endfield.exe||UIPlatform`。

配套要一个「从当前窗口抓取」的辅助：读 `GetClassNameW` + `GetWindowTextW` 把三段填进列表。
`tests/window-probe.cpp` 里已经有这套取值的代码，可以直接搬。

### 14.3 每应用的音频设置

如果 14.1 选 B，每行复选框天然可以同时管画面与音频；如果选 A，音频已经有独立的
「范围 + 列表」，够用，不必再叠加一层。

### 14.4 建议的实施顺序

1. 14.2 的三段式解析（纯逻辑改动，`window-tracker.cpp` 的 `matches()` 加一段，风险低）
2. 14.1 的 A 方案（禁用列表），与音频 exclude 复用
3. 视体验反馈再决定要不要做 B

理由：先把「匹配粒度」做对，再谈「临时开关」的交互形式——前者是功能，后者是偏好。

