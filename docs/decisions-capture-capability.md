# 决策记录：非 GUI 入口的截图识别能力

> 状态：**已评审通过**（2026-12-09 起草，同日用户确认三项开放问题，见 §9；决策后的实施变更见 §10）
> 关联：`docs/ARCHITECTURE.md`、`docs/USAGE_GUIDE.md`、`docs/TESTING.md`
> 决策来源：用户提问「非 ui 版本，没有截图识别的能力。你认为这个怎么解决？」

---

## 1. 问题陈述

### 1.1 现象

GUI 版（`OCR_qf.exe`）的识别页有三个入口：**截图 / 粘贴图 / 粘贴文字**。
非 GUI 入口（CLI / HTTP / DLL）只能拿到**已存在的图片**，没有「现场截一块屏幕」的能力。

### 1.2 现状核查（源码实测，非推测）

| 入口 | 可接受的输入 | 关键代码位置 |
|---|---|---|
| GUI `OCR_qf` | 截图（覆盖层框选）、剪贴板图、剪贴板文字 | `app/ui/ui_flow.cpp:12`（`#include "app/screen_capture.hpp"`）、`ui_flow.hpp:35`（`runFlow(st, source)`，source 0/1/2） |
| CLI `ocr_qf_cli` | `--image` / `--clipboard-image` / `--text` / `--clipboard-text` | `cli/main.cpp:170-182`（`srcCount` 四选一硬校验） |
| HTTP `ocr_qf_http` | `image_base64`（`POST /ocr`、`/ocr_translate`） | `http/main.cpp:512-522`（四条路由） |
| DLL `ocr_qf_api` | `ocr_qf_ocr_image(ptr,len)` / `ocr_qf_ocr_file(path)` | `dll/ocr_qf_api.hpp:56,62` |

### 1.3 根因判定

**不是能力缺失，是模块耦合位置不对。**

三条支撑证据：

1. **`app/screen_capture.cpp` 不含任何 EUI-NEO 依赖。**
   它的 include 只有 `<windows.h>`、`<windowsx.h>`、`<cstring>`、`<cmath>`、`<cstdio>`、`<string>`、`diag_log.hpp`（`diag_log.hpp` 又只依赖 `<windows.h>` + `core/diag_switch.hpp`）。
   整个 638 行里没有一处 `eui::` / `components::`。

2. **它的输出格式正好是下游要的入参格式。**
   `captureScreenRegion()` 返回 BMP 文件字节（`app/screen_capture.cpp:105` `regionToBmp`），
   而 `core/session.hpp:107` 的 `runOcrAndTranslate(const AppConfig&, const std::vector<unsigned char>& img, bool)` 吃的就是同一形态的 BMP 字节（`--image` 走的 `cli::readFileBytes` 也是这个）。

3. **CMake 已经证明它可以脱离 GUI 编译。**
   `CMakeLists.txt:271-288` 的 `capture_test` / `capture_cancel_test` 两个目标只链接 `user32 gdi32`，不链接 EUI-NEO，且都在 CI 的构建范围内。

结论：把截图能力交给非 GUI 入口，**不需要新写截图逻辑，只需要改「谁能引用它」**。

### 1.4 但有一个真实障碍

`captureScreenRegion()` 的签名是**无参无状态**的，内部依赖一组匿名命名空间全局变量：

```
app/screen_capture.cpp:43-98
  g_screenBmp / g_screenW / g_screenH    抓屏结果与尺寸
  g_selRect / g_selValid                 选区矩形
  g_phase / g_dragStart / g_pressActive  交互阶段机
  g_overlayDone / g_cancelled            会话结束标志
  g_overlay / g_ovDC / g_ovBmp / g_ovBuf / g_ovW / g_ovH   覆盖窗资源
  g_cursor / g_cursorValid               十字准星位置
```

单实例 GUI 里这没问题（一次只有一个截图会话）。但 **HTTP 是常驻服务**：
`http/main.cpp:480` 每连接起一个 `std::thread`，两个客户端同时请求截图 →
两个线程同时写 `g_screenBmp`、同时 `CreateWindowEx` 覆盖窗、互相把对方的选区踩掉。
`OcrSession` 有 `mtx_` 保护（`core/session.hpp:88`），截图模块**没有**。

这就是为什么「直接接入 HTTP」不能当纯增量做。

---

## 2. 目标与非目标

### 目标

- G1：CLI 能在脚本里「截一块屏幕并识别」，无需先存成文件。
- G2：HTTP / DLL 获得同等能力，四个入口能力对齐。
- G3：截图逻辑保持单一实现，GUI 与非 GUI 共用，不出现第二份抓屏代码。
- G4：并发安全 —— 截图会话在多线程环境下不互相污染。
- G5：无交互（headless）抓屏可被自动化/定时任务使用，不阻塞等人操作。

### 非目标

- N1：**不引入第三方截图库**（不引 Windows Canvas /_DXGI 之外的新依赖）。当前 `BitBlt` 路线保留。
- N2：**不改 OCR 识别管线**。本决策只涉及「图片从哪来」，`core/session` 与引擎层零改动。
- N3：**不追求多显示器/高 DPI 完美支持**。当前 `grabScreen` 用 `GetSystemMetrics(SM_CXSCREEN)` 取主屏尺寸，
  多显示器与 DPI 缩放问题是**既存限制**，本决策不扩大也不修复它（记为已知限制 §6.2）。
- N4：**不做全局热键**。全局热键需要常驻消息钩子，属于「常驻守护进程」范畴，超出本次范围。

---

## 3. 方案对比

| 方案 | 做法 | 改动量 | 风险 | 覆盖面 | 判定 |
|---|---|---|---|---|---|
| **A. 只给 CLI 加覆盖层** | `screen_capture.cpp` 加进 `ocr_qf_cli` 源列表 + 链 `user32 gdi32`；`srcCount` 4→5 | 极小 | 低 | 仅 CLI | 治标。HTTP/DLL 仍缺 |
| **B. 抽 `core/screen_grab/` 全接** | 截图模块提到 `core/`，CLI/HTTP/DLL 全接入 | 中 | **中高**（要改 HTTP 并发模型） | 四入口 | 目标正确，但不能一步做 |
| **C. 只做无头抓屏** | `--capture-full` / `--capture-window` / `--capture-rect`，纯 `BitBlt`，零交互 | 小 | **极低** | CLI/HTTP/DLL | 增量安全，立刻可用 |

**采用：C 先行，B 收尾（两步走）。**

理由：
- C 的风险几乎为零（纯新增函数、纯新增参数、不碰任何既有路径），且直接命中主场景 ——
  「脚本里想截屏识别」要的是**可编程**，不是**弹个框让人拖**。
- B 的阻塞交互在 HTTP 上是**另一种设计问题**（服务端等人操作 → 远程/无头机器上死锁），
  需要独立的安全设计（§5.3），不该和 C 混在一次改动里。
- 两步之间不需要回退：C 落地后 B 只是「再多加一条交互路径」。

---

## 4. 第一步：无头抓屏（C）

### 4.1 模块划分

新建 `core/screen_grab/`，与 `core/session.cpp` 同层，**不依赖 EUI-NEO**：

```
core/screen_grab/
  screen_grab.hpp     公开接口（本节 §4.2）
  screen_grab.cpp     抓屏 + 裁剪 + 编码 BMP
  screen_grab_test.cpp 单元测试（纯函数：区域钳制、编码）
```

**为什么不直接复用 `app/screen_capture.cpp`：**
那个文件的主体（约 550 行）是覆盖窗交互（`overlayProc` / `drawOverlay` / 防串扰时间门），
无头抓屏只需要其中两个函数：`grabScreen`（:151）与 `regionToBmp`（:105）。
把这两个函数**提取**到新模块，比把 638 行整体搬进 `core/` 再让 CLI 背 550 行死代码更干净。

**第二步（B）会怎么处理这份重复：**
第二步把 `app/screen_capture.cpp` 也搬进 `core/screen_grab/`，让它 `#include "screen_grab.hpp"`
复用第一步的 `grabScreen`/`regionToBmp`，删掉自己那份拷贝。
即：**第一步的提取是第二步的前提，不是浪费。**

### 4.2 公开接口

```cpp
// core/screen_grab/screen_grab.hpp
#pragma once
#include <string>
#include <vector>

namespace ocr_qf {
namespace grab {

// 抓屏范围
enum class Source {
    Full,      // 整个主屏
    Window,    // 按窗口标题匹配，取该窗口客户区+边框
    Rect,      // 指定屏幕矩形
    Monitor,   // 指定显示器序号（第 0 块 = 主屏）—— 第一版未实现，见 §9 决定 1
};

struct Request {
    Source source = Source::Full;
    std::string windowTitle;          // Source::Window 用：标题子串匹配
    int x = 0, y = 0, w = 0, h = 0;   // Source::Rect 用：屏幕坐标
    int monitorIndex = 0;             // Source::Monitor 用（第一版未实现，见 §9 决定 1）
    bool includeCursor = false;       // 是否把光标画进结果（默认不含，与 GUI 现行为一致）
};

// 抓屏结果
struct Shot {
    bool ok = false;
    std::vector<unsigned char> bmp;   // BMP 文件字节，可直接喂 runOcrAndTranslate
    int width = 0, height = 0;
    std::string error;                // 失败原因（供退出码/JSON error 字段）
    int error_code = 0;               // 见 §4.4
};

// 主入口：按 Request 抓屏，返回 BMP 字节。失败时 ok=false + error_code。
Shot grabScreenRegion(const Request& req);

// ── 纯函数（可单测，无 Win32 窗口交互）──
// 把任意矩形钳制到 [0,0,screenW,screenH] 内；完全在外则返回 false。
bool clampRect(int x, int y, int w, int h, int screenW, int screenH,
               int& ox, int& oy, int& ow, int& oh);

// 按窗口标题找最顶层匹配窗口，取其矩形（含边框）。找不到返回 false。
bool findWindowRect(const std::string& titleSubstring, int& x, int& y, int& w, int& h);

// 从 24 位 DIB 裸像素裁剪出指定区域并编码为 BMP 文件字节。
// 与 app/screen_capture.cpp:105 的 regionToBmp 同算法，提取为可测函数。
// dibStride = 源 DIB 行跨度（字节）；0 = 默认 dibW*3（未对齐 DIB）。
// GetDIBits 产出的 DIB 行按 4 字节对齐，未对齐宽度须显式传 paddedRow。
// （2026-12-16 更新：增第 7 参 dibStride，默认 0 向后兼容，见 §10.3）
std::vector<unsigned char> regionToBmp(const unsigned char* dib,
                                       int dibW, int dibH,
                                       int x, int y, int w, int h,
                                       int dibStride = 0);
} // namespace grab
} // namespace ocr_qf
```

**设计要点说明（why）：**

- **为什么返回 `Shot` 结构体而不是裸 `vector<unsigned char>`**：
  现有 `captureScreenRegion()` 用「返回空 vector」表示失败/取消，
  调用方无法区分「用户取消」「抓屏失败」「屏幕为 0」。
  无头场景下这三者的处理完全不同（取消→退出码 8，失败→4/7，空屏→警告），
  必须带 `error_code`。GUI 侧第二步接入时也可平滑升级（`ok` + `bmp` 双字段）。

- **为什么 `includeCursor` 默认 false**：
  `BitBlt` 抓不到系统光标（`app/screen_capture.cpp:93` 注释已记录此事实，
  这也是 GUI 要自绘十字准星的原因）。默认行为与 GUI 一致，避免「CLI 截图里有光标、GUI 没有」的不一致。

- **为什么 `Source` 用 enum 而不是四个独立函数**：
  CLI 的参数解析天然要产出「一个请求」，四个函数会让 `cli/main.cpp` 的 `srcCount`
  校验变成四路互斥判断。enum + Request 让参数校验收敛成一处。

### 4.3 各入口的参数契约

#### CLI（`cli/main.cpp`）

新增第五种输入源 `--capture-*`，与现有四种**互斥**（`srcCount` 4→5）：

```
--capture-full              截取整个主屏
--capture-window <标题>      截取标题匹配的窗口（子串匹配，取最顶层）
--capture-rect x,y,w,h      截取指定屏幕矩形
```

> `--capture-monitor <n>`（按显示器序号）**第一版不实现**：
> 传该参数直接报 `error_code=8`「未支持」，不静默回落主屏。
> 理由见 §6.2（多显示器需 `EnumDisplayMonitors` + DPI 处理）与 §9 决定 1。
> 接口层保留 `Source::Monitor` 枚举位，实现留到后续。

- `--capture-*` 与 `--image` / `--clipboard-image` / `--text` / `--clipboard-text` 同时出现 → 退出码 2（参数冲突）。
- 输出 JSON 的 `input` 字段填 `capture:full` / `capture:window:<标题>` / `capture:rect:x,y,w,h`
  （`capture:monitor:n` 留待 `Source::Monitor` 实现后启用）
  （与现有 `image:<path>` / `clipboard-image` 风格一致）。
- 帮助文本（`cli/main.cpp:56` `printHelp`）的「输入（四选一）」改为「输入（五选一）」。

示例：
```bash
# 截全屏并识别，输出单行 JSON
ocr_qf_cli.exe --capture-full --engine onnx

# 截「记事本」窗口并翻译成英文
ocr_qf_cli.exe --capture-window 记事本 --translate --target-lang en

# 截屏幕左上 800x600 区域
ocr_qf_cli.exe --capture-rect 0,0,800,600
```

#### HTTP（`http/main.cpp`）

新增两条路由（**无头，不阻塞等人**）：

```
POST /ocr_capture
  body: { "source": "full" | "window" | "rect",
          "window": "记事本",          // source=window 时
          "rect": [x,y,w,h],          // source=rect 时
          "engine": "onnx",           // 可选，覆盖基线
          "translate": false, "target_lang": "en" }
  → 抓屏 + 识别 + （可选）翻译，一次返回

POST /capture
  body: { 同上，但不含 translate 字段 }
  → 只抓屏，返回 { "image_base64": "...", "width": ..., "height": ... }
```

- **`source` 只支持 `full` / `window` / `rect` 三种**。
  `Source::Monitor`（§4.2）在 HTTP 侧**不注册**：传 `"monitor"` 返回 `400` +
  「HTTP 入口不支持 monitor 源」。理由：`Monitor` 需要 `EnumDisplayMonitors` 实现，
  且多显示器语义在远程调用场景下没有意义（调用方看不到服务器有几块屏）。
  接口里保留枚举位，但第一版实现在 HTTP 路由层就拒掉，不静默回落主屏。
- `/capture` 的价值：让远程客户端能「让服务器截个图给我看」，而不必自己截了再传 base64。
- 令牌要求与现有 `/ocr` 一致（`http/main.cpp:118` 的规则：除 `GET /health` 与 OPTIONS 外全需令牌）。
- **不加**交互式框选路由（见 §5.3）。

#### DLL（`dll/ocr_qf_api.hpp`）

新增两个导出（纯 C ABI，与现有风格一致）：

```c
// 抓屏到内存（返回 BMP 字节），调用方自己决定拿去干什么。
// 返回 0 = 成功；非 0 = ocr_qf_last_error() 的描述。
OQR_API int ocr_qf_capture(const OqrCaptureRequest* req,
                           unsigned char* out, size_t out_size, size_t* out_len);

// 抓屏 + 识别一步到位（内部走 ocr_qf_capture + ocr_qf_ocr_image）。
OQR_API int ocr_qf_capture_ocr(const OqrCaptureRequest* req,
                               char* out, size_t out_size, size_t* out_len);
```

`OqrCaptureRequest` 是与 `grab::Request` 对应的 C 结构体（`extern "C"`，字段平铺，无 std 类型）。

### 4.4 退出码与错误码

CLI 现有退出码（`cli/main.cpp:15-22`）：0 成功 / 1 未分类 / 2 参数 / 4 引擎启动 / 5 OCR / 6 翻译 / 7 输入读取。

**新增 8 = 抓屏失败**，与 7（输入读取失败）区分开：

| 码 | 含义 | 触发条件 |
|---|---|---|
| 7 | 输入读取失败 | 现有：文件不存在 / 剪贴板为空 |
| **8** | **抓屏失败** | **新增：抓屏 API 失败 / 窗口未找到 / 矩形越界且无法钳制 / 屏幕尺寸为 0** |

理由：7 的语义是「你给我的输入我读不到」，8 是「你要我现场抓，我抓不到」。
脚本里想区分「文件路径写错了」和「那个窗口已经关了」，必须分开。

`grab::Shot::error_code` 取值：
- `0` 成功
- `7` 抓屏 API 层失败（`GetDC`/`CreateCompatibleBitmap`/`BitBlt` 返回失败）
- `8` 目标未找到（`Source::Window` 标题无匹配 / `Source::Monitor` 未实现或序号越界）
- `9` 矩形非法（`w<=0` 或 `h<=0`，或钳制后为空）

CLI 把 7/8/9 统一映射为进程退出码 8，细节写进 JSON 的 `error` 字段。

### 4.5 构建改动

```cmake
# 新增：无头抓屏模块（不依赖 EUI-NEO，链接 user32/gdi32）
add_library(ocr_qf_screen_grab STATIC
    core/screen_grab/screen_grab.cpp
)
target_include_directories(ocr_qf_screen_grab PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(ocr_qf_screen_grab PRIVATE /utf-8)
target_compile_definitions(ocr_qf_screen_grab PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_screen_grab PUBLIC user32 gdi32)
```

然后 `ocr_qf_cli` / `ocr_qf_http` / `ocr_qf_api` / `OCR_qf`(GUI) 四个目标各加一行
`target_link_libraries(... ocr_qf_screen_grab)`，源列表不用逐个改（静态库已含实现）。

> **为什么用静态库而不是把 .cpp 塞进每个目标的源列表**：
> 当前 `OCRQF_ENGINE_SOURCES` 变量已经被 4 个目标重复引用，
> 再加一个同样的变量会让 CMakeLists 更臃肿。静态库目标让「链接 user32 gdi32」
> 这件事只写一次，且 `target_link_libraries(... PUBLIC)` 自动传播链接依赖。

### 4.6 测试计划

新增 `core/screen_grab/screen_grab_test.cpp`，注册进 ctest：

| 用例 | 断言 |
|---|---|
| `clampRect` 正常区域内 | 原样返回，`true` |
| `clampRect` 部分越界（左上角 -100） | 钳到 0,0，宽高相应缩减 |
| `clampRect` 完全在外 | 返回 `false` |
| `clampRect` 零宽/零高 | 返回 `false` |
| `regionToBmp` 尺寸一致性 | 输出 BMP 头 `biWidth/biHeight` 与请求一致 |
| `regionToBmp` 像素正确性 | 已知 DIB 输入 → 解出 BMP 像素与预期逐字节相等 |
| `regionToBmp` 行对齐 | `paddedRow` 为 4 的倍数（BMP 规范） |
| `findWindowRect` 不存在标题 | 返回 `false` |
| `grabScreenRegion(Full)` 实机 | `ok=true`，`bmp` 非空，尺寸 == `SM_CXSCREEN × SM_CYSCREEN` |

前 8 项是**纯函数测试**，可在 CI（无桌面会话）跑通吗？
**不能全跑** —— `findWindowRect` 与 `grabScreenRegion` 需要桌面会话。
GitHub Actions 的 `windows-latest` runner **有**交互式桌面会话，`BitBlt` 抓屏可用
（这是既存事实：`capture_test`/`capture_cancel_test` 已在 CI 里跑，见 `docs/TESTING.md`）。
但仍需注意：**runner 上是虚拟显卡，抓到的可能是空白桌面**。
因此实机用例只断言「`ok=true` + 尺寸正确」，**不断言内容**。

预估：新增 1 个 ctest 目标，测试数 17 → 18（本地）/ 15 → 16（CI，若运行时 dll 齐备）。

---

## 5. 第二步：覆盖层框选接入（B）

### 5.1 模块搬迁

```
app/screen_capture.cpp  →  core/screen_grab/screen_capture.cpp
app/screen_capture.hpp  →  core/screen_grab/screen_capture.hpp
```

- `app/ui/ui_flow.cpp:12` 的 include 路径改为 `core/screen_grab/screen_capture.hpp`。
- `CMakeLists.txt` 中 `OCR_qf`（:120）、`capture_test`（:272）、`capture_cancel_test`（:283）
  三处源列表路径同步更新。
- `screen_capture.cpp` 改为 `#include "screen_grab.hpp"`，删掉自己那份 `grabScreen`/`regionToBmp`
  拷贝，改调第一步提取出的函数。

**为什么是 `core/` 而不是留在 `app/`**：
`app/` 现在的语义是「GUI 专属 + 共享测试工具」（`app/ui/` 全是 EUI-NEO 代码）。
一个不含 EUI-NEO 的模块放 `app/` 会持续误导后来者「这是 GUI 的东西」。
`core/` 已有 `cli_utils`（GUI/CLI/DLL 共用）的先例，放这里语义一致。

### 5.2 接口改造：消除全局状态

现有签名 `std::vector<unsigned char> captureScreenRegion()`（无参）必须改。

**方案：引入会话对象 + 会话内局部状态。**

```cpp
// core/screen_grab/screen_capture.hpp
namespace ocr_qf {
namespace grab {

struct CaptureOptions {
    // 交互外观
    int dimLevel = 150;        // 选区外暗化系数（现 kDim，0..255）
    int crossHalf = 24;        // 准星半长（现 kCrossHalf）
    // 超时：HTTP 场景需要，GUI 场景可设 0 = 无限等
    int timeoutMs = 0;
    // 取消回调：超时/外部取消时调用（可为空）
    // 注：跨线程取消用 atomic<bool> 更简单，见下方 CancelToken
};

// 取消令牌：调用方持有，可在另一线程置位以取消截图会话。
// 用 atomic 而非回调，避免回调的线程安全问题。
class CancelToken {
public:
    void cancel();
    bool cancelled() const;
private:
    std::atomic<bool> flag_{false};
};

// 框选截图。必须在独立线程调用（覆盖窗由调用线程创建并泵送消息）。
// opts 为交互配置；token 可空（GUI 单次截图不需要取消）。
// 返回 Shot（§4.2）：用户取消 → ok=false, error_code=8。
Shot captureScreenRegion(const CaptureOptions& opts, CancelToken* token);

} // namespace grab
} // namespace ocr_qf
```

**改造内容**（`app/screen_capture.cpp` 的匿名命名空间全局变量 → 会话局部）：

| 现全局变量 | 改造后归属 |
|---|---|
| `g_screenBmp` / `g_screenW` / `g_screenH` | 会话局部（`CaptureSession` 结构体） |
| `g_selRect` / `g_selValid` / `g_phase` / `g_dragStart` / `g_pressActive` | 会话局部 |
| `g_overlayDone` / `g_cancelled` | 合并进 `CancelToken` + 会话局部 |
| `g_overlay` / `g_ovDC` / `g_ovBmp` / `g_ovBuf` / `g_ovW` / `g_ovH` | 会话局部（RAII 包装，杜绝泄漏） |
| `g_cursor` / `g_cursorValid` | 会话局部 |

**为什么用 `CancelToken` 而不是取消回调**：
回调函数指针的调用线程不确定（可能在 `PostMessage` 的窗口过程里被调），
容易踩到「回调里又去动截图状态」的重入问题。
`atomic<bool>` 是无锁的，窗口过程里只需 `if (token->cancelled()) { ... }`，无重入风险。

**为什么必须做 RAII 包装 GDI 资源**：
现有代码在 6 个失败分支里手工 `DeleteDC`/`DeleteObject`（`screen_capture.cpp:517,540`），
且 `return {}` 早退时有漏放风险。会话对象析构统一释放，新增失败分支不会漏。

### 5.3 HTTP 侧的安全设计

**核心问题**：HTTP 请求触发的框选截图会**阻塞到人在服务器机器上操作为止**。
如果服务器是远程机器 / 无头机器 / 无人值守，这个请求会永久挂住，
并且**占着一个连接线程**（`http/main.cpp:74` 已有线程数上限保护，但挂住的线程仍占额）。

**采用方案（用户已确认）：默认关闭，需显式开关。**

开关有**两个来源**，优先级：命令行 > config.ini > 默认关闭。
命令行来源保证「显式启动」的语义（临时开一次不必改配置）；
config.ini 来源让用户能在 GUI 里长期配置（见 §5.5）。

```
ocr_qf_http.exe --enable-interactive-capture
```

- **默认不注册** `POST /capture-interactive` 路由。
  未开启时请求该路由 → `404`，响应体说明「交互式截图未启用，请用 --enable-interactive-capture 启动，
  或改用 POST /capture（无头）」。
- 开启后注册，且**强制**：
  1. **超时**：`CaptureOptions::timeoutMs` 取配置值 `external.http.capture_timeout_sec`
     （默认 60 秒，合法域 10~300，见 §5.5）。超时返回 `408` + JSON 错误，
     不让请求无限挂住。
  2. **串行化**：截图会话用独立互斥锁串行（**不能复用 `OcrSession::mtx_`** ——
     那把锁保护的是引擎，截图挂在引擎锁上会让「等用户框选」期间所有 OCR 请求一起阻塞）。
     第二个并发请求直接返回 `409 Conflict`（「已有一个截图会话进行中」），不排队。
  3. **令牌**：与 `/ocr` 一致，必须携带。
  4. **绑定警告**：若同时配了 `--bind 0.0.0.0`（或 `external.http.bind` 为非回环），
     启动时打警告「交互式截图已启用且绑定全网卡，局域网内任何持令牌者可触发服务器屏幕截图」。
     这与 `http/main.cpp:399` 现有的「绑 0.0.0.0 无令牌」警告是同一思路的延伸。
     **但不拒绝启动**——与令牌不同，交互式截图至少还有「人得在机器前」这道物理门槛，
     且用户可能就是有意要这个能力。

**为什么串行而不排队**：
排队意味着第二个用户要在第一个用户框选完之前干等，且等待时间不可预测。
`409` 让客户端立刻知道「有人在操作」，可以重试或放弃。GUI 的语义也是「一次只有一个截图会话」。

### 5.4 GUI 侧改动

`app/ui/ui_flow.cpp` 的 `runFlow(st, source)`：
- source 0（截图）分支改为调 `grab::captureScreenRegion({}, nullptr)`（无超时、无取消令牌）。
- 返回值从 `vector<unsigned char>` 变 `Shot`，`ui_flow_work.cpp:99` 附近的空判断改为 `!shot.ok`。
- **行为零变化**：取消仍返回空、仍不触发识别（`capture_cancel_test` 的判定标准需同步改为 `!ok`）。

### 5.5 新增配置项：GUI「外部入口」页可控

**用户确认**：交互式截图的超时时长要在 UI 版「外部入口」设置页里可配。

#### 配置字段（`config/app_config.hpp`）

```cpp
// ── HTTP 交互式截图（第二步引入，默认关闭）──
// external.http.interactive_capture：是否允许 HTTP 客户端触发服务器屏幕框选截图。
// 默认 false（关闭）。开启后 ocr_qf_http 注册 POST /capture-interactive 路由。
// 命令行 --enable-interactive-capture 优先级高于本配置（可临时开而不改配置）。
// 安全提示：开启 + 非回环 bind 时，局域网内持令牌者可触发服务器截屏；
// http/main.cpp 启动时会打警告（不拒绝启动）。
bool external_http_interactive_capture = false;

// external.http.capture_timeout_sec：交互式截图等待用户框选的超时秒数。
// 合法域 10~300（clampCaptureTimeout 钳制），默认 60。
// 超时返回 HTTP 408。仅 external_http_interactive_capture=true 时有意义。
int external_http_capture_timeout_sec = 60;
```

#### 钳制常量与函数（与既有 `kClamp*` 体系一致）

```cpp
// config/app_config.hpp
inline constexpr int kClampCaptureTimeoutMin = 10;   // 秒，下限
inline constexpr int kClampCaptureTimeoutMax = 300;  // 秒，上限
inline constexpr int kClampCaptureTimeoutDefault = 60;

// 交互式截图超时钳制：非正值回落默认 60；正数钳 10~300。
int clampCaptureTimeout(int v);
```

**为什么下限是 10 秒**：低于 10 秒用户来不及把覆盖层看清并开始框选
（覆盖层出现 → 看清暗化范围 → 拖拽 → 松开，正常操作约 3~8 秒）。
设 5 秒会导致「经常还没开始拖就超时」，比超时更让人困惑。

**为什么上限是 300 秒**：HTTP 连接线程挂着等人，上限越高越容易被占满
（`http/main.cpp:74` 已有线程数上限保护）。5 分钟是「人离开一下再回来」的合理边界，
再长应该改用别的机制（比如异步任务 + 轮询），不在本次范围。

#### loadConfig / saveConfig / validateConfig 三处同步

```cpp
// loadConfig 键解析（紧跟 external.http.token 之后）
} else if (key == "external.http.interactive_capture") {
    cfg.external_http_interactive_capture =
        (val == "1" || val == "true" || val == "True" || val == "yes");
} else if (key == "external.http.capture_timeout_sec") {
    // 非数字/空值回落默认 60（与 external.http.port 的容错风格一致）
    cfg.external_http_capture_timeout_sec =
        validIntInRange(val, kClampCaptureTimeoutMin, kClampCaptureTimeoutMax)
            ? std::atoi(val.c_str()) : kClampCaptureTimeoutDefault;
}

// saveConfig 写盘（紧跟 external.http.token 之后）
fout << "external.http.interactive_capture="
     << (safe.external_http_interactive_capture ? "1" : "0") << "\n";
fout << "external.http.capture_timeout_sec="
     << safe.external_http_capture_timeout_sec << "\n";

// validateConfig 末尾兜底（与 external_http_port 校验同位置）
cfg.external_http_capture_timeout_sec =
    clampCaptureTimeout(cfg.external_http_capture_timeout_sec);
```

> **注意**：`loadConfig` 里用 `validIntInRange` 而非直接 `atoi` + `clamp`，
> 是为了让「手写了 `abc`」和「手写了 `99999`」走不同分支——
> 前者是格式错误（回落默认 + 可选警告），后者是越界（钳制）。
> 若不想引入新工具函数，也可以直接 `atoi` 后交给 `clampCaptureTimeout`，
> 但那样 `abc`（atoi→0）会被当成「非正值」回落 60，语义上恰好也对。
> **实现时二选一即可，不要两种都写**（建议后者，少一个函数）。

#### GUI 渲染（`app/ui/ui_external_page.cpp`）

在现有 `extCard("ext_http", ...)` 的 `extra` lambda 里追加两个控件，
排在 `ext_http_port` / `ext_http_bind` 之后：

```cpp
// 3) 交互式截图开关（复用 extCard 已有的 checkbox 样式）
auto chkIc = components::checkbox(ui, "ext_http_ic_chk");
chkIc.text(live.cfg.external_http_interactive_capture
               ? "交互式截图：已开启（点击关闭）"
               : "交互式截图：已关闭（点击开启）")
   .checked(live.cfg.external_http_interactive_capture)
   .size(inW, 32.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(style.th);
chkIc.onChange([&live](bool on) {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    live.cfg.external_http_interactive_capture = on;
    ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
});
chkIc.build();
widgets::addInfo(ui, "ext_http_ic_chk",
    "开启后 HTTP 服务注册 POST /capture-interactive：客户端发请求 → 服务器屏幕弹出全屏框选层，"
    "等人框选后返回截图并识别。需要有人物理在服务器前操作；超时未操作返回 408。"
    "同时绑定非回环地址时，局域网内持令牌者可触发截屏——请谨慎开启。", 16.0f, 16.0f, style, inW, tipZ);

// 4) 超时时长滑块（与设置页 toast_duration_sec 滑块同款写法）
char capTimeoutLabel[64];
std::snprintf(capTimeoutLabel, sizeof(capTimeoutLabel),
              "交互式截图超时：%d 秒（范围 10-300）",
              live.cfg.external_http_capture_timeout_sec);
ui.text("ext_http_cap_timeout_label").text(capTimeoutLabel)
   .fontSize(widgets::scaledFont(style.fs, 12.0f))
   .width(core::SizeValue::fill()).wrap(true)
   .color(components::theme::withOpacity(style.th.text, 0.72f))
   .horizontalAlign(core::HorizontalAlign::Left).build();
auto capTimeoutSlider = components::slider(ui, "ext_http_cap_timeout");
capTimeoutSlider.value(static_cast<float>(live.cfg.external_http_capture_timeout_sec))
                 .range(10.0f, 300.0f).step(5.0f)
                 .size(inW, 28.0f).theme(style.th);
capTimeoutSlider.onChange([&live](float v) {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    live.cfg.external_http_capture_timeout_sec =
        ocr_qf::clampCaptureTimeout(static_cast<int>(v));
    ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);  // 防抖落盘
    app::requestUpdate();
});
capTimeoutSlider.build();
```

**为什么开关用 `saveConfig` 而滑块用 `requestConfigSave`**：
这是既有代码的既定分工（`ui_external_page.cpp:95` 开关走立即落盘、
`ui_settings_page.cpp:164` 滑块走防抖）。开关是离散动作、一次点击一次写；
滑块是连续拖动，防抖避免密集 IO。**不要统一成一种**，会破坏既有一致性。

**为什么超时滑块在开关关闭时仍然显示**：
与设置页「AI 识别卡」的既定教训一致（`ui_settings_page.cpp:216` 注释记录：
用「配置非空」做显示门槛会形成死循环——没配就看不到控件、看不到就配不了）。
常显 + 灰色提示更安全。若要表达「当前未生效」，在标签文案里带一句即可。

#### config.example.ini 同步

在 `external.http.token=` 之后追加：

```ini
# HTTP 交互式截图（默认关闭）：
# 开启后 ocr_qf_http 注册 POST /capture-interactive —— 客户端发请求，
# 服务器屏幕弹出全屏框选层，等人框选后返回截图并识别。
# 需要有人物理在服务器前操作；命令行 --enable-interactive-capture 优先级更高。
# 注意：与非回环 bind 同开时，局域网内持令牌者可触发服务器截屏。
external.http.interactive_capture=0
# 交互式截图等待框选的超时秒数（10-300，默认 60）。超时返回 HTTP 408。
external.http.capture_timeout_sec=60
```

#### 测试

新增到 `app/validate_config_test.cpp`（既有目标，不新增 ctest 项）：

| 用例 | 断言 |
|---|---|
| `clampCaptureTimeout(0)` | 回落 60 |
| `clampCaptureTimeout(-5)` | 回落 60 |
| `clampCaptureTimeout(5)` | 钳到 10 |
| `clampCaptureTimeout(60)` | 原样 60 |
| `clampCaptureTimeout(9999)` | 钳到 300 |
| 手写 `external.http.capture_timeout_sec=abc` | 回落 60 |
| 手写 `=99999` | 钳到 300 |
| 缺键（旧配置升级） | 保持默认 false / 60 |
| 手写 `interactive_capture=yes` | true |

### 5.6 测试计划

**截图模块（新增/改造的测试目标）**

| 用例 | 判定 |
|---|---|
| `capture_cancel_test`（既有） | 判定标准从 `size()==0` 改为 `!ok`；两场景仍须返回取消 |
| `capture_test`（既有） | 同步改判定；验证新接口在「独立线程 + GLFW 环境」下仍正常 |
| `capture_phys_test`（既有） | 同步改判定 |
| **新增** 超时用例 | `opts.timeoutMs=500` + 不注入任何事件 → 断言 500ms 后返回取消（error_code=8） |
| **新增** 取消令牌用例 | 起线程调截图，主线程 200ms 后 `token.cancel()` → 断言返回取消 |
| **新增** 并发用例 | 两线程同时调 `captureScreenRegion` → 断言第二个立即拿到失败，第一个不受污染 |
| **新增** GDI 资源用例 | 连续跑 100 次成功+取消混合 → 断言 GDI 对象计数不增长（`GetProcessHandleCount` 或 GDI 句柄计数） |

**配置层（并入既有 `validate_config_test`，不新增 ctest 目标）**

见 §5.5 末尾的 9 例表格（`clampCaptureTimeout` 边界 + loadConfig 容错 + 旧配置升级兼容）。

---

## 6. 已知限制（继承，不修复）

### 6.1 `BitBlt` 抓不到独占全屏内容

`grabScreen`（`app/screen_capture.cpp:151`）用 `GetDC(nullptr)` + `BitBlt`。
这条路线抓不到：
- 独占全屏的 DirectX / Vulkan 应用（游戏全屏模式）
- 部分硬件加速的视频渲染（可能抓到黑帧）

要支持得换 `Windows.Graphics.Capture`（Win10 1803+）或 DX_duplication，
属于**引入新依赖 + 新 API 面**，超出 N1 范围。记为已知限制。

### 6.2 多显示器与 DPI

`GetSystemMetrics(SM_CXSCREEN/SM_CYSCREEN)` 只返回**主屏**尺寸。
多显示器环境下副屏内容抓不到；系统 DPI 缩放非 100% 时坐标可能错位。
`Source::Monitor`（§4.2）提供的是「按序号选屏」的**扩展点**，
但真正实现需要 `EnumDisplayMonitors` + `GetDpiForMonitor`，
本次只在接口上留位，实现留到后续（**不装样子**：第一版 `Monitor` 选项若未实现则直接报 `error_code=8`「未支持」，不静默返回主屏）。

### 6.3 覆盖层在 HTTP 场景的固有局限

即使开了 `--enable-interactive-capture`：
- 客户端**看不到**覆盖层长什么样（框选发生在服务器屏幕上）
- 用户必须**物理位于服务器前**
- 无法远程教程式引导

这是设计约束，不是 bug。文档（`docs/USAGE_GUIDE.md`）须写明，避免用户误用。

---

## 7. 实施顺序与验收

### 第一步（无头抓屏）

| # | 动作 | 验收 |
|---|---|---|
| 1 | 新建 `core/screen_grab/screen_grab.{hpp,cpp}`，提取 `grabScreen`/`regionToBmp`/`clampRect`/`findWindowRect` | 编译通过 |
| 2 | 新建 `screen_grab_test.cpp` + CMake 目标 + ctest 注册 | 纯函数用例全绿 |
| 3 | CMake 加 `ocr_qf_screen_grab` 静态库 | configure 通过 |
| 4 | `cli/main.cpp` 加 4 个 `--capture-*` 参数 + 退出码 8 + 帮助文本 | `--capture-full` 端到端识别成功 |
| 5 | `http/main.cpp` 加 `POST /capture` 与 `POST /ocr_capture` | curl 实测两条路由 |
| 6 | `dll/ocr_qf_api.hpp` + `dll/ocr_qf_dll.cpp` 加两个导出 | `ocr_qf_dll_test` 实测 |
| 7 | 文档：`USAGE_GUIDE`（CLI/HTTP/DLL 新参数）、`API_REFERENCE`（新路由/新导出）、`CHANGELOG`、`TESTING`（新测试数） | 文档与实现一致 |
| 8 | 全量构建（**须用 VS IDE，`cmake --build` 在本机触发 MSBuild Access violation**） | `/W4` 自有警告 0 |

**第一步完成后即可交付使用**，第二步是增强。

### 第二步（覆盖层接入）

| # | 动作 | 验收 |
|---|---|---|
| 1 | `config/app_config.hpp` + `.cpp` 加两个字段 + `clampCaptureTimeout` + 三处同步（load/save/validate） | `validate_config_test` 新增 9 例全绿 |
| 2 | `config.example.ini` 追加两键 + 注释 | 与 `saveConfig` 输出键集一致 |
| 3 | 模块搬到 `core/screen_grab/`，改 3 处 CMake 源列表 + 1 处 include | GUI/测试全编译通过 |
| 4 | 全局状态 → 会话局部 + RAII | 100 次混合跑 GDI 句柄不增长 |
| 5 | 接口改 `CaptureOptions` + `CancelToken` | 超时/取消用例通过 |
| 6 | GUI 侧 `ui_flow.cpp`/`ui_flow_work.cpp` 适配 | 手动冒烟：截图/取消/识别三条路径 |
| 7 | `ui_external_page.cpp` 加开关 + 超时滑块 | 手动冒烟：开关落盘、滑块拖动、ⓘ 提示 |
| 8 | HTTP `--enable-interactive-capture` + 读配置 + 超时 + 409 串行 + 绑定警告 | 未开启时 404；开启后超时返回 408 |
| 9 | 文档 + 本文件状态改「已实施」 | — |

**步骤 1~2 可以先行**：配置字段与钳制函数是纯增量，不影响任何既有行为，
且能在第一步（无头抓屏）期间就把「超时时长」这个值的来源定下来，
避免第二步回头改配置层。

---

## 8. 风险清单

| 风险 | 影响 | 缓解 |
|---|---|---|
| CI runner 上 `BitBlt` 抓到空白桌面 | 实机用例断言失败 | 实机用例只断言 `ok` + 尺寸，不断言像素内容 |
| 第一步提取 `regionToBmp` 时算法走样 | 截图与 GUI 不一致 | 第二步删除拷贝改调共用函数；第一步先加像素级单测锁死行为 |
| HTTP 交互式截图被滥用（远程触发别人屏幕） | 安全 | 默认关闭 + 令牌 + 绑定警告（§5.3） |
| 截图模块与 `OcrSession` 锁互相拖累 | HTTP 吞吐下降 | 截图用独立互斥，绝不复用引擎锁（§5.3） |
| GUI 行为回归（取消/识别路径） | 用户可见 | `capture_cancel_test`/`capture_test`/`capture_phys_test` 三个既有测试守着 + 手动冒烟 |
| 多显示器用户报 bug | 支持成本 | §6.2 写进已知限制 + `USAGE_GUIDE` 明示；`Monitor` 选项未实现就明确报错 |

---

## 9. 开放问题（已全部确认，2026-12-09）

| # | 问题 | 用户决定 | 落到文档哪里 |
|---|---|---|---|
| 1 | `--capture-window` 是否还需要按进程名/类名/Z 序匹配 | **不做** | §4.3 CLI 只做「标题子串 + 最顶层」；`Source` 枚举保留但不扩展匹配方式 |
| 2 | `POST /capture` 是否加 `--save-to` 存文件参数 | **不做** | §4.3 HTTP 只返回 base64，不提供文件系统写入接口 |
| 3 | 交互式截图超时 60 秒是否合适 | **合理，且要在 GUI 外接设置中可配** | 新增 §5.5：配置项 `external.http.capture_timeout_sec`（10~300，默认 60）+ `external.http.interactive_capture` 开关，GUI「外部入口」页加 checkbox + slider |

### 由决定 3 派生的两处调整

1. **`Source::Monitor` 在 HTTP 侧不注册**（§4.3）：
   决定 1「不做额外匹配方式」的延伸。`monitor` 源需要 `EnumDisplayMonitors` 实现，
   且远程调用场景下「服务器第几块屏」对调用方无意义。
   传 `"monitor"` 直接返回 `400`，不静默回落主屏。CLI 侧同理：`--capture-monitor`
   第一版实现为「明确报 `error_code=8` 未支持」，而非假装支持。

2. **超时值从硬编码常量改为配置驱动**（§5.3 / §5.5）：
   原设计写死 `timeoutMs = 60000`。现改为读 `external.http.capture_timeout_sec`，
   钳制域 10~300，默认 60。命令行 `--enable-interactive-capture` 仍保留
   （优先级高于配置），用于「临时开一次而不改配置」的场景。

---

## 10. 决策后的实施变更（2026-12-15 ~ 12-16）

> 本节记录决策评审通过后的实施变更。正文 §1~§9 保持原决策记录不动；两处冲突时以本节为准。

### 10.1 A1 选区直抓（922cf97，2026-12-15）

`app/screen_capture.cpp` 的 `captureScreenRegion()` 不再走「整屏快照 + `regionToBmp` 裁切」：

1. **预览**：`grab::grabFullScreen` 抓全屏，仅供覆盖层暗化预览（`g_screenBmp`）；
2. **框选**：覆盖窗交互框选不变；
3. **最终输出**：覆盖窗销毁后 `grabRegionToBmp(g_selRect)` 对屏幕 DC 直接 BitBlt 选区尺寸区域（源矩形 = 选区，部分出屏自动裁剪）→ GetDIBits 24bit → `grab::regionToBmp` 恒等裁切编码。

配套变化：

- 新增 `PreviewBmpGuard`（析构 clear `g_screenBmp` + `shrink_to_fit`）：预览位图会话结束即释，idle 基线 −11MB，不跨流常驻；
- 删本地 `grabScreen` / `regionToBmp` / `g_screenW` / `g_screenH`——**§4.1「第二步（B）会怎么处理这份重复」提前兑现**（拷贝已删、改调 `grab::regionToBmp`/`grabFullScreen`），但 §5.1 的模块搬迁与 §5.2 的 `CaptureOptions`/`CancelToken` 改造**仍未实施**；
- 固有取舍：预览 = 冻结快照（会话开始抓），最终输出 = 实时像素（选区结束瞬间抓）；选区期间屏幕变化则两者略有差异。

### 10.2 B5 诊断日志归一（0abb9a5，2026-12-15）

- `app/diag_log.hpp` 新增 `inline dlog()`（`log()` 别名），为全项目诊断日志单一入口；
- `core/diag_switch.hpp` 只留跨层共享开关（`diagEnabledSlot`/`setDiagEnabled`/`isDiagEnabled`，默认关）+ 轮转常量 `kDiagMaxLogBytes=2MB`；Win32 细节归 `app/diag_log.hpp`；
- `engines/onnx/ort_refine.cpp` 的 `refineDiagLog` 删自带 writer（fopen_s/轮转/时间戳）改转发 `diag::dlog`。

### 10.3 `regionToBmp` 第 7 参 `dibStride` + GetDIBits 对齐闪退修复（未提交，2026-12-16）

- `grab::regionToBmp` 增第 7 参 `int dibStride = 0`（0 = 默认 `dibW*3`，向后兼容）；实现 `srcStride = (dibStride > 0) ? dibStride : dibW * 3`；
- `app/screen_capture.cpp` 的 `grabRegionToBmp` 按 `rh*paddedRow` 分配 DIB（`paddedRow=(rw*3+3)&~3`）并传 `paddedRow`——修 `rw*3` 非 4 倍数时 GetDIBits 24bit 每行实写 `rh*paddedRow` 溢出的闪退；
- `CMakeLists.txt` 的 `ocr_qf_add_interactive_test` 补链 `ocr_qf_screen_grab`（`app/screen_capture.cpp` 调 `grab::regionToBmp`/`grabFullScreen`，修 3 个交互测试 LNK2019）。