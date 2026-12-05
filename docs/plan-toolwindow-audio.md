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
