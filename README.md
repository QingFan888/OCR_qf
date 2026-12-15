# OCR_qf

<p align="center">

⚠️⚠️⚠️ **纯 AI 项目 · 自娱自乐之作 · 不建议用于生产环境** ⚠️⚠️⚠️

**本项目完全由 AI 工具辅助编写**，是作者尝试学习 AI 工具的自娱自乐之作。
代码未经生产级打磨，**不建议尝试**用于任何生产环境。

</p>

---

OCR_qf 是一个基于 C++17 的多形态 OCR + 翻译工具，提供 **GUI / CLI / HTTP API / DLL** 四种部署形态，全部复用同一套核心逻辑（`core/` + `engines/`），差异仅在于部署方式。支持两种 OCR 引擎（AI / Onnx）与四种翻译后端（MyMemory / OnlineApi / LocalHttp / LlamaCpp），可在 Windows 上独立运行。

> **2026-12-09 架构变更**：tiny（Python 子进程）/ paddle（外部 exe）两条引擎路线已移除，引擎层改为**注册表模式**（`core/ocr_engine.{hpp,cpp}`），新增引擎无需改动 core 层，详见 [CHANGELOG](CHANGELOG.md) 与 `core/ocr_engine.hpp` 头部注释。

## 功能特性

- **多形态部署**：GUI（EUI-NEO）、CLI 命令行工具、HTTP RESTful 服务、DLL 动态链接库（纯 C ABI，支持 C/C++/Python ctypes/C# P/Invoke 调用）
- **双引擎 OCR**：AI（大模型，OpenAI 兼容 vision 接口——OpenAI / Doubao / Kimi / Zhipu / Ollama 等均用同一格式，只需配 URL + Key + 模型名）、Onnx（原生 C++ ONNX Runtime，无 Python 子进程、GPU 可选、常驻低延迟）
- **四翻译后端**：MyMemory（免 API Key）、OnlineApi、LocalHttp、LlamaCpp（本地大模型）
- **多输入源**：图像文件、剪贴板图像、纯文本、剪贴板文本
- **识别排版纠错**：按阅读顺序排序识别块、段落聚合拼接、低置信度与 l/1 混淆按块黄色高亮提示（GUI）
- **大图分块检测**（onnx 引擎）：大图按块滑窗检测 + 跨块去重，绕开 det 960px 缩放上限，提升小字检出率（`det.tile_size`，默认 384）
- **低置信度二次识别**（onnx 引擎）：置信度低于阈值的块放大后重识别，更可信才替换；高置信块直通零开销（`rec.refine`，默认开 / `rec.refine_threshold`）
- **低置信块定向增强预处理**（onnx 引擎）：二次识别的低置信块 crop 先做「灰度化 + CLAHE 对比度增强」再进 rec，提升模糊/低对比度/光照不均场景的识别准确率；高置信块不受影响（`rec.enhance`，默认开）
- **低置信块 AI 复核**（onnx 引擎 + AI 视觉模型，**2026-12-10 新增**）：主识别 + 二次识别之后置信度仍低于阈值的块裁成小图，一次性交给 AI 视觉模型重读并替换结果；复核块带标记、状态栏与结果卡横幅提示复核块数；未配置 AI 地址 / 复核失败 / 开关开但地址未配时均有明确状态栏提示，设置页就地黄字提醒（`ai.refine_enabled`，默认关 / `ai.refine_threshold` / `ai.refine_max_blocks`）
- **推理性能调优**（onnx 引擎）：ORT 推理线程数默认「自动」，按 min(逻辑核数, 8) 显式设置——高核机器上不再铺满常驻线程拖垮 GUI（`rec.intra_threads`）；图优化等级默认扩展档（`rec.graph_opt`）
- **配置校验集中化**：`validateConfig()` 统一钳制全部数值范围（GUI onChange / CLI / HTTP / DLL 读配置共用同一套规则），load/save 两侧兜底，config.ini 永远合法
- **结果区一键清空 / 分块折叠**：「清空」按钮清除原文、译文、识别块、分段、可信度与性能磁贴；原文与译文各带独立折叠/展开按钮，互不影响
- **截图取景更亮**：框选覆盖窗的选区外暗化系数由 100 调整为 150（约 0.59 亮度），保留「选区明亮、选区外变暗」对比的同时不遮挡取景
- **引擎热缓存**：常驻引擎避免重复初始化，第二次调用耗时降低约 90%
- **线程安全**：互斥锁 + 每请求本地配置副本，支持并发请求
- **统一错误码**：CLI 退出码 / DLL 返回值 / HTTP `error_code` 三处一致（0/2/4/5/6/7/8）
- **HTTP 接口标准化（2026-12-09）**：除自有 `/ocr` 外，新增 **Umi-OCR 兼容**（`POST /api/ocr`）与 **OpenAI 兼容**（`POST /v1/chat/completions`）两条路由——StarPie 等第三方工具不改代码即可直连。注意 OCR_qf 是 OCR 引擎而非视觉大模型，OpenAI 端点只返回识别文本。契约见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.12 / §1.13
- **零外部依赖**：HTTP 服务仅依赖 Winsock（`ws2_32`），CLI/DLL 仅依赖 WinHTTP（`winhttp`）
- **应用重启**：设置页「应用」卡与系统托盘菜单（显示 / 重启 / 退出）均提供重启入口，安全保存配置后重启应用，让会话级设置（推理线程数 / 图优化等级 / 分块块大小）重新加载

## 安装方式

### 构建环境要求

- Windows（Windows SDK 10.0.26100.0）
- MSVC 14.51.36231（Visual Studio 2022 Insiders）
- Ninja 构建工具
- CMake 3.14+
- EUI-NEO v0.6.7 二进制 SDK（**仅 GUI 目标需要**，见下方 `OCRQF_BUILD_GUI` 开关）

> **没有 EUI-NEO SDK 也能构建**：GUI 目标 `OCR_qf` 是全项目唯一依赖 EUI-NEO 的目标，
> 但 `find_package` 在 configure 阶段就生效，SDK 缺失会导致整个工程无法配置。
> 故提供开关 `OCRQF_BUILD_GUI`（默认 `ON`）：传 `-DOCRQF_BUILD_GUI=OFF` 即跳过
> SDK 查找与 GUI 目标，只构建 CLI / HTTP / DLL / bench 与 20 个单元测试。
> CI（GitHub Actions）就是这么跑的。开关为 `ON` 却找不到 SDK 时**显式报错**而非静默跳过。

### 构建步骤

```bash
# 1. 导出 MSVC / SDK 环境变量（以 VS Insiders 为例）
export MSVC="E:/Functional/Microsoft Visual Studio/Insiders/VC/Tools/MSVC/14.51.36231"
export SDK="C:/Program Files (x86)/Windows Kits/10"
export PATH="$MSVC/bin/HostX64/x64:$MSVC/../Common7/Tools:$SDK/bin/10.0.26100.0/x64:$PATH"
export INCLUDE="$MSVC/include;$SDK/Include/10.0.26100.0/ucrt;$SDK/Include/10.0.26100.0/um;$SDK/Include/10.0.26100.0/shared"
export LIB="$MSVC/lib/x64;$SDK/Lib/10.0.26100.0/ucrt/x64;$SDK/Lib/10.0.26100.0/um/x64"

# 2. 配置（注意：CMake 4.4 + VS Insiders 下必须显式传 /MD /EHsc，
#    否则链接 EUI-NEO 静态库会报 __imp_* 未解析）
mkdir -p build && cd build
MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..
# 无 EUI-NEO SDK 的环境改传：
# MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" -DOCRQF_BUILD_GUI=OFF ..

# 3. 构建（按需选择目标）
ninja OCR_qf          # GUI（需 EUI-NEO SDK；OCRQF_BUILD_GUI=OFF 时无此目标）
ninja ocr_qf_cli      # CLI
ninja ocr_qf_http     # HTTP 服务
ninja ocr_qf_api      # DLL
ninja ocr_qf_dll_test # DLL 验证宿主
ninja ocr_qf_bench    # 分段性能基准（start/recognize/stop 三段计时）
ninja tests           # 一次编译全部 20 个单元测试（CI 用同一目标）
```

### 一键打包

```bash
cd build
MSYS2_ARG_CONV_EXCL="*" cmake --install . --prefix "../OCR_qf-vX.Y.Z-win64"   # 产出发布包布局（见 PACKAGING.md §1）
```

`install()` 装入四产物（GUI / CLI / HTTP / DLL+.lib）、运行时 dll（探测到才装）、assets（字体 / 图标 / models）、docs/ 整目录与顶层文档；`ocr_qf_bench` 不进包。三处缺口仍需手动补（Font Awesome 字体、config.ini 生成、VC++ redist）——详见 [PACKAGING.md](PACKAGING.md) §4.1。

### 测试

```bash
cd build
ctest --output-on-failure        # 20 个测试（本地 dll 齐全），全部应通过
# 或逐个运行：./validate_config_test.exe 等，详见 docs/TESTING.md
```

CI 覆盖 20 个测试目标 + 全量 `/W4` 警告检查（自有代码警告数 > 0 即失败）；CI 无运行时 dll，ctest 实跑 18 项（session_json / enhance_crop 不注册）；
**GUI 目标不参与 CI 回归**（runner 上拿不到私有 SDK），`app/` 下的编译错误须靠本地构建发现。

### 部署目录结构

```
build/
├── OCR_qf.exe           # 统一入口：默认 GUI，--cli / --http 分发（需 EUI-NEO）
├── ocr_qf_cli.exe       # CLI（由 OCR_qf.exe --cli 转发调用）
├── ocr_qf_http.exe      # HTTP 服务（由 OCR_qf.exe --http 转发调用）
├── ocr_qf_api.dll       # DLL（需 vcruntime140.dll + msvcp140.dll）
├── ocr_qf_api.lib       # DLL 导入库（静态链接宿主用）
├── ocr_qf_dll_test.exe  # DLL 验证宿主
├── ocr_qf_bench.exe     # 分段性能基准（可选）
├── config.ini           # 配置文件（外部入口开关 / HTTP 端口地址等）
├── engines/             # OCR 引擎（ai / onnx；2026-12-09 起 tiny/paddle 已移除）
├── onnxruntime.dll      # Onnx 引擎动态库（另需 opencv_world455.dll）
└── assets/models/       # 模型文件、字体（含 PP-OCRv6_tiny 的 det/rec.onnx）
```

## 使用说明

### 统一入口 `OCR_qf.exe`

只需记住 `OCR_qf.exe` 一个名字，它按第一个参数分发到 GUI / CLI / HTTP：

| 命令 | 行为 |
|---|---|
| `OCR_qf.exe` / `OCR_qf.exe --gui` | 启动图形界面（默认） |
| `OCR_qf.exe --cli <参数>` | 转发到 `ocr_qf_cli.exe`，stdout 与退出码原样透传 |
| `OCR_qf.exe --http <参数>` | 转发到 `ocr_qf_http.exe`，常驻服务 |
| `OCR_qf.exe --help` | 弹窗显示用法 |

```bash
OCR_qf.exe --cli --image test.png
OCR_qf.exe --http --port 8080
```

CLI/HTTP 仍是独立 exe（console 子系统，保证 stdout 可用）；入口只做参数转发与退出码透传。DLL 是库，由宿主程序加载，不经过该入口。

> **外部入口开关**：GUI 侧边栏「外部入口」页可分别开启/关闭 CLI / HTTP / DLL。开关写入 `config.ini`（`external.cli.enabled` 等），统一入口分发前检查开关，DLL 的 `ocr_qf_init` 也会检查。关闭后对应形态不可用（弹窗提示并返回 2）。

### GUI

```bash
./OCR_qf.exe
```

双击启动，侧边栏 + 卡片化工作台界面，支持 OCR 识别、翻译、剪贴板操作、字体设置。

侧边栏含「外部入口」设置页：可分别开启/关闭 CLI / HTTP / DLL 三种外部集成（自动检测产物是否就绪、HTTP 服务是否在运行），并可修改 HTTP 服务的监听端口与绑定地址（`external.http.port` / `external.http.bind`），避免端口冲突。开关与地址写入 `config.ini`。

**应用重启 / 退出**：设置页「应用」卡提供「重启」「退出」两个按钮，系统托盘右键菜单为「显示 / 重启 / 退出」。两者都会安全地保存当前配置、关闭常驻 OCR 引擎、释放单实例互斥体；重启随后启动新进程并退出旧进程——用于让仅重启生效的会话级设置（`rec.intra_threads` 推理线程数、`rec.graph_opt` 图优化等级、`det.tile_size` 分块块大小）重新加载；退出则不启新实例，直接结束本进程。识别进行中时两者均被拒绝并提示。

**界面主题**：设置页「界面」卡提供 6 套主流配色主题（`Blue` 蓝 / `Green` 绿 / `Purple` 紫 / `Orange` 橙 / `Red` 红 / `Dark` 深色），切换即时生效并写入 `config.ini`（`ui.theme`）。主题只改颜色、不改布局与交互；「复制成功」提示弹窗配色随主题自动适配。各主题文字与背景对比度均满足 WCAG AA（≥4.5:1）。全局默认字体为微软雅黑（正常无衬线字体），强调色只用于分段选中/主按钮等交互态，卡片标题与指标数值为中性色，视觉层级清晰不拥挤。

**识别结果卡片**：识别文本按阅读顺序排序、段落聚合拼接；存在低置信度块（< 0.75）或疑似 l/1 混淆块时，结果卡顶部显示黄色警示横幅，原文中仅对问题块按段渲染警示黄，其余保持正常色。结果卡顶部为「复制OCR内容 / 复制翻译 / 清空」三按钮（清空后原文、译文、识别块、分段、可信度与性能磁贴一并归零，状态栏提示「已清空识别结果」）。原文与译文各带独立的「折叠 / 展开」按钮，可单独收起某一区块。设置页「引擎路径」卡可开关「大图分块检测（onnx）」（`det.tile_size`，默认 384）、「低置信度二次识别（onnx）」（`rec.refine`，默认开，阈值 `rec.refine_threshold`，默认 0.75）、「低置信块增强预处理（onnx）」（`rec.enhance`，默认开，需配合 `rec.refine=1`）与「扩展图优化」（`rec.graph_opt`，默认开），并可设置「推理线程数」（`rec.intra_threads`，0=自动，按 min(逻辑核数, 8) 生效）。

**识别后行为**：设置页「识别后行为」卡集中识别完成后的联动选项——「识别后自动复制」（`ui.auto_copy`，默认开）、「复制成功提示弹窗」开关（`ui.toast_enabled`，关闭后不再弹出提示框）与提示弹窗的持续时长、两行字号。弹窗仅在自动复制开启且输入源为截图/剪贴板图时弹出。

### CLI 命令行工具

```bash
# 识别图像文件（默认引擎读 config.ini）
./ocr_qf_cli.exe --image path/to/image.png

# 指定 onnx 引擎（原生 C++，无 Python 子进程）
./ocr_qf_cli.exe --image path/to/image.png --engine onnx --no-translate

# 识别剪贴板图像
./ocr_qf_cli.exe --clipboard-image

# 翻译文本
./ocr_qf_cli.exe --text "hello world" --translate --target-lang zh-CN

# 识别 + 翻译（图像）
./ocr_qf_cli.exe --image path/to/image.png --translate --target-lang zh-CN

# 服务器抓屏（无头抓屏，2026-12-09 新增）：整屏 / 窗口 / 矩形
./ocr_qf_cli.exe --capture-full --engine onnx --no-translate
./ocr_qf_cli.exe --capture-window 记事本 --engine onnx --no-translate
./ocr_qf_cli.exe --capture-rect 0,0,800,600 --engine onnx --no-translate
```

**输出**：stdout 输出单行 JSON，日志走 stderr。
**退出码**：`0`=成功，`2`=参数错误，`4`=引擎错误，`5`=OCR 失败，`6`=翻译失败（识别结果仍返回），`7`=输入文件不存在，`8`=抓屏失败（`--capture-*` 现场抓屏失败）。

详见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §4（CLI 形态）。

### HTTP API 服务

```bash
./ocr_qf_http.exe --port 8080 --bind 127.0.0.1
```

> **端口/地址可在 GUI「外部入口」页修改**：`external.http.port`（默认 8080）与 `external.http.bind`（默认 127.0.0.1）写入 `config.ini`，服务启动时读取为默认值；命令行 `--port` / `--bind` 显式传参时优先覆盖。改配置后需重启服务生效。端口冲突时服务报 `bind 失败` 退出，改端口即可。
>
> **访问令牌**：`bind` 为非回环地址（`0.0.0.0` 或局域网 IP）时**必须**配置令牌（≥8 位），否则拒绝启动。推荐 `--token-file <path>` 或环境变量 `OCR_QF_HTTP_TOKEN`——`--token <t>` 会出现在进程命令行里，同机任何能列进程的用户都看得到。详见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.1。

**路由**：

| 路由 | 方法 | 功能 |
|---|---|---|
| `/health` | GET | 健康检查 |
| `/ocr` | POST | OCR 识别（JSON body，`image_base64` 字段） |
| `/translate` | POST | 文本翻译（JSON body，`text` / `source_lang` / `target_lang`） |
| `/ocr_translate` | POST | OCR + 翻译组合 |
| `/capture` | POST | **服务器抓屏**，返回 base64 BMP + 尺寸（JSON body，`source` / `window` / `rect` 字段，2026-12-09 新增） |
| `/ocr_capture` | POST | **服务器抓屏 + 识别**一步到位（同上，另可带 `engine` / `translate` / `target_lang`，2026-12-09 新增） |

**curl 示例**：

```bash
curl -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d '{"image_base64": "iVBORw0KGgo...", "translate": false}'
```

详见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §6（HTTP 形态）。

### DLL 动态链接库

```c
#include "dll/ocr_qf_api.hpp"

// 1. 初始化（config_path 为 NULL 时读取 DLL 目录的 config.ini）
int rc = ocr_qf_init(NULL);

// 2. 识别图像文件
char out[65536]; size_t out_len = 0;
rc = ocr_qf_ocr_file("path/to/image.png", 0, NULL, out, sizeof(out), &out_len);
// 结果 JSON 写入 out，长度 out_len

// 3. 翻译
rc = ocr_qf_translate(b"hello world", NULL, NULL, out, sizeof(out), &out_len);

// 4. 抓屏 + 识别一步到位（2026-12-09 新增；ocr_qf_capture 只抓屏则不需要 init）
OqrCaptureRequest req = {OQR_CAPTURE_FULL, NULL, 0, 0, 0, 0, 0};
rc = ocr_qf_capture_ocr(&req, 0, NULL, out, sizeof(out), &out_len);

// 5. 错误信息
const char* err = ocr_qf_last_error();

// 6. 释放资源
ocr_qf_shutdown();
```

**Python ctypes 示例**：

```python
import ctypes
dll = ctypes.WinDLL(r"build/ocr_qf_api.dll")
buf = ctypes.create_string_buffer(65536)
ln = ctypes.c_size_t(0)
dll.ocr_qf_init(None)
rc = dll.ocr_qf_ocr_file(b"test.png", 0, None, buf, len(buf), ln)
print(rc, json.loads(buf.raw[:ln.value]))
dll.ocr_qf_shutdown()
```

详见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §7（DLL 形态）。

## 目录结构

```
OCR_qf/
├── app/              # GUI 入口 + 截图管线 + 统一入口
│   ├── launcher.cpp        # OCR_qf.exe：默认 GUI，--cli / --http 转发
│   ├── main.cpp            # EUI-NEO GUI 入口：compose 骨架 + 侧边栏 + 单实例
│   ├── ui/                 # GUI 页面与构件（按职责拆分）
│   │   ├── ui_state.*      # AppState/RenderState、状态锁、引擎缓存、配置加载
│   │   ├── ui_flow.*       # runFlow/doWork/剪贴板/Toast 弹窗/刷新线程
│   │   ├── ui_theme.*      # 语义化主题系统（6 套配色：蓝/绿/紫/橙/红/深色）
│   │   ├── ui_widgets.*    # 卡片/ⓘ 提示浮层/输入框/复选框等通用构件
│   │   ├── ui_recognize_page.*  # 识别页（结果卡片、警示横幅、分段渲染、清空/折叠）
│   │   ├── ui_settings_page.*   # 设置页（界面主题/字号 / AI / 引擎路径 / 翻译参数 / 识别后行为 / 应用重启）
│   │   └── ui_external_page.*   # 外部入口页（CLI / HTTP / DLL 开关）
│   ├── screen_capture.cpp/.hpp  # 屏幕截图 + 覆盖窗
│   ├── tray.cpp            # 自写 Win32 系统托盘（中文菜单「显示/重启/退出」、左键恢复）
│   ├── instance_control.cpp/.hpp  # 单实例控制（互斥体/窗口激活/重启交接）
│   └── diag_log.hpp        # 诊断日志
├── core/             # 核心逻辑（CLI/HTTP/DLL 共用）
│   ├── session.cpp/.hpp    # 门面：统一 runOcr / runTranslate / JSON / OcrSession（引擎常驻 + 互斥锁）
│   ├── ocr_engine.cpp/.hpp  # OCR 引擎调度
│   ├── translator.cpp/.hpp  # 翻译后端调度
│   ├── types.hpp        # 公共类型定义（OcrResult / 阅读顺序排序 / 分段渲染）
│   ├── text_fix.cpp/.hpp   # OCR 文本后处理（l/1 混淆检测）
│   ├── refine_select.hpp   # 二次识别候选选择与合并纯逻辑（低置信块筛选 / 更可信才替换）
│   ├── block_dedup.hpp     # 分块后文本级重复框去重纯逻辑（文本归一化 / 几何近似 / 合并策略）
│   ├── cli_utils.cpp/.hpp   # 共享工具函数
│   └── screen_grab/        # 无头抓屏模块（2026-12-09 新增，CLI/HTTP/DLL 共用）
│       └── screen_grab.hpp/.cpp  # grabScreenRegion / clampRect / regionToBmp / findWindowRect / grabFullScreen
├── engines/          # OCR + 翻译引擎实现（注册表模式，见 core/ocr_engine.hpp）
│   ├── ai/             # AI 大模型（多服务商）
│   ├── onnx/           # Onnx OCR（原生 C++ ORT，无 Python 子进程）
│   │   ├── ort_engine.cpp/.hpp  # 引擎实现（ORT C API 动态加载 + det/rec 管线 + 分块检测 + 二次识别）
│   │   ├── det_tile.cpp/.hpp    # det 分块滑窗纯几何辅助（分块规划 / 多边形 IoU / 跨块去重）
│   │   ├── char_dict.hpp        # 6906 维 CTC 字符字典
│   │   ├── deps/                # ORT/OpenCV 头文件 + pyclipper 源码
│   │   ├── runtime/             # onnxruntime.dll + opencv_world455.dll/lib
│   │   └── README.md            # onnx 引擎说明（设计 / 管线 / 分块 / 性能 / 验证）
│   └── translate/      # 翻译后端（MyMemory/OnlineApi/LocalHttp/LlamaCpp）
├── bench/            # 分段性能基准
│   └── bench_main.cpp   # ocr_qf_bench：start/recognize/stop 三段计时
├── config/           # 配置解析
│   └── app_config.cpp/.hpp
├── cli/              # CLI 命令行工具
│   └── main.cpp
├── http/             # HTTP API 服务
│   └── main.cpp
├── dll/              # DLL 动态链接库
│   ├── ocr_qf_api.hpp   # 导出接口（纯 C ABI）
│   ├── ocr_qf_dll.cpp   # DLL 实现
│   └── test_dll.cpp     # 验证宿主
├── assets/           # 模型文件、字体
├── tools/            # 测试图生成器与辅助工具
│   ├── test_ai_refine.cpp     # AI 复核无人值守实测（CMake 目标 test_ai_refine）
│   ├── make_big_test.cpp / make_blur_test.cpp / make_hard_test.cpp  # 各类测试图生成器
│   ├── make_lowcontrast_img.cpp  # 生成低对比度测试图（rec.enhance 端到端验证用）
│   ├── make_repeat_test_img.cpp  # 连续重复字符测试图（CTC 解码回归验证；2026-12-13 自 app/ 迁入）
│   └── make_ico.py / palette_check.py / probe_vlm.py  # 辅助脚本
├── tests/            # 测试（2026-12-13 起不再混居 app/）
│   ├── unit/              # 20 个纯逻辑单元测试（ctest 回归；tests 聚合目标一次编译）
│   └── interactive/       # 3 个截图管线交互测试（capture / capture_cancel / capture_phys，需桌面会话，手动跑）
├── docs/             # 文档
│   ├── USAGE_GUIDE.md       # 主使用文档：四形态完整指南
│   ├── ARCHITECTURE.md      # 架构文档：分层 / 模块 / 数据流 / 关键常量
│   ├── TESTING.md           # 测试文档：单元测试清单、ctest 运行方式、CI 覆盖范围
│   ├── API_REFERENCE.md     # 接口契约：HTTP / DLL / CLI
│   ├── DEVELOPMENT.md       # 开发指南：仓库布局 / 构建 / 测试 / 提交约定 / 已知坑
│   ├── decisions-engine-path.md  # 决策记录：引擎路径存原始相对值
│   ├── decisions-capture-capability.md  # 决策记录：无头抓屏能力接入
│   └── decisions-memory-creep.md  # 决策记录：GUI 逐流内存爬升定性
├── .github/workflows/ci.yml  # CI：20 个测试目标 + /W4 警告门禁（GUI 目标不参与）
├── config.ini        # 默认配置（逐行注释）
└── CMakeLists.txt    # 构建配置（含 OCRQF_BUILD_GUI 开关与 tests 聚合目标）
```

## 配置说明

`config.ini` 位于 `build/` 目录（首次运行时自动复制），修改后重启程序生效。

| 配置项 | 说明 |
|---|---|
| `engine` | OCR 引擎：`AI` / `Onnx`（2026-12-09 起 Tiny / Paddle 已移除，旧配置残留值静默回落 `Onnx`） |
| ~~`ai.provider`~~ | **2026-12-10 已废弃删除**。原值 `OpenAiCompatible` / `Doubao` / `Kimi` / `Zhipu` / `Ollama`——这 5 家全部提供 OpenAI 兼容接口，AI 引擎构造的就是标准 chat completions 请求体，该键无任何消费点，厂商差异由 `ai.api_url` / `ai.api_key` / `ai.model` 表达。旧配置残留行被静默忽略，下次保存时自然抹掉 |
| `translate.backend` | 翻译后端：`MyMemory` / `OnlineApi` / `LocalHttp` / `LlamaCpp` |
| `translate.online_api_model` | 翻译「OnlineApi」后端的模型名（**2026-12-10 新增**）。此前该后端借用 `ai.model`（AI OCR 的视觉模型名），但翻译卡没有模型名输入框——拿 `qwen2.5-vl` 之类视觉模型翻译文本会失败/乱码且无处可改。现独立成键，与 `translate.local_http_model` / `translate.llamacpp_model` 对称；**留空则沿用 `ai.model`**（兼容旧配置） |
| `ai.refine_enabled` | 低置信块 AI 复核开关（`1` = 开；`0` = 关，**默认**；**2026-12-10 新增**）。开启后 onnx 主识别 + 二次识别之后置信度仍低于 `ai.refine_threshold` 的块裁成小图，一次性交给 AI 视觉模型重读并替换结果（状态栏提示复核块数）。AI 是网络往返（秒级）且可能被幻觉改错，默认关闭；需 `ai.api_url` 已配置，仅 onnx 引擎生效。**未配置地址时自动跳过并在状态栏提示「AI 复核已开启但未配置 AI 地址，已跳过」**（2026-12-10 提示补全，此前静默跳过）；设置页在开关开 + 地址空时就地黄字提醒 |
| `ai.refine_threshold` | AI 复核触发阈值：低于该值的块才送 AI（范围 0.1~0.99，默认 `0.9`；**2026-12-10 新增**）。刻意高于 `rec.refine_threshold`（0.75）——实测 onnx 对糊图「自信地错」，字符级错误（O→0、Q→0）的块置信度仍 >0.88，0.5 阈值零触发；0.9 才能覆盖「高置信但错」的硬块。复核块会标记「AI 已复核」+ 横幅提示，可人工核对 |
| `ai.refine_max_blocks` | 单次最多复核块数（范围 1~20，默认 `5`；**2026-12-10 新增**）。防止糊图一次送几十块，请求体与延迟失控；超出时按置信度取最低的 N 块 |
| `translate.enabled` | 是否执行翻译（`1` = 开；`0` = 只识别，**默认**） |
| `translate.source_lang` | 源语言（`auto` = 自动检测） |
| `translate.target_lang` | 目标语言（如 `zh-CN`） |
| `ui.auto_copy` | 识别后自动复制结果到剪贴板（`1` = 开，**默认**） |
| `ui.theme` | 界面主题：`Blue` / `Green` / `Purple` / `Orange` / `Red` / `Dark`（设置页「界面」卡可切换，即时生效；旧配置无此键时默认 `Blue`） |
| `ui.toast_enabled` | 识别成功提示弹窗总开关（`1` = 开，默认；`0` = 关闭后不再弹出。仅在 `ui.auto_copy=1` 且为 OCR 源时生效；旧配置无此键时默认开启） |
| `ui.font_size` | 结果文本字号（范围 10~40，超范围自动钳制） |
| `ui.tray_on_close` | 关闭时最小化到系统托盘（`1` = 开；`0` = 点「X」直接退出，下次启动生效） |
| `ui.toast_duration_sec` | 识别成功提示弹窗持续秒数（`0` = 不弹；范围 0~10，超范围自动钳制） |
| `ui.toast_font_size` | 提示弹窗识别文本字号（范围 8~48，超范围自动钳制） |
| `ui.toast_font_size_line1` | 提示弹窗第一行（"已复制到剪贴板"）字号（范围 8~48，超范围自动钳制） |
| `det.tile_size` | onnx 大图分块检测块大小（px）：`0` = 关闭（整图检测）；`384` = **默认**（推荐，2026-12-10 起由 512 下调：大图瞬时峰值 -38%、耗时 -20%）；范围 64~4096，仅 onnx 引擎生效 |
| `rec.refine` | onnx 低置信度二次识别开关（`1` = 开，**默认**；`0` = 关），仅 onnx 引擎生效 |
| `rec.refine_threshold` | 二次识别置信度阈值：低于该值的块触发放大重识别（范围 0.1~0.99，默认 `0.75`） |
| `rec.enhance` | onnx 低置信块定向增强预处理开关（`1` = 开，**默认**；`0` = 关）：二次识别的 crop 先做「灰度化 + CLAHE 对比度增强」再进 rec，提升模糊/低对比度场景准确率；需配合 `rec.refine=1`，仅 onnx 引擎生效 |
| `rec.intra_threads` | ORT 推理线程数（`0` = 自动，**默认**：按 min(逻辑核数, 8) 显式设置，高核机器不再铺满常驻线程）；显式值范围 1~256 原样使用；需重启引擎 |
| `rec.graph_opt` | ORT 图优化等级（`0` = ORT_ALL；`1` = 扩展 ORT_EXTENDED，**默认**）；需重启引擎 |
| `rec.arena_limit_mb` | ORT CPU 内存 arena 上限（MB）。**默认 `2048`**（2026-12-10 起；`0` = 关闭上界恢复旧行为，不推荐）。`>0` 时注册带上限的共享 arena 并关闭 session 默认 arena，大区域识别的私有字节被压在上限内（实测 2048 上限下引擎常驻 ~35MB、4 轮稳定，无上限时单轮冲 5.5GB）。范围 256~16384；设置页可改，需重启引擎 |
| `paths.onnx_model_dir` | Onnx 引擎模型目录（默认 `assets/models/PP-OCRv6_tiny`，含 `det/det.onnx`、`rec/rec.onnx`） |
| `paths.onnx_runtime` | Onnx 引擎 `onnxruntime.dll` 路径（空时自动探测） |
| `external.cli.enabled` | CLI 外部入口开关（`1` = 开；统一入口 `--cli` 检查此开关） |
| `external.http.enabled` | HTTP 外部入口开关（`1` = 开；统一入口 `--http` 检查此开关） |
| `external.dll.enabled` | DLL 外部入口开关（`1` = 开；`ocr_qf_init` 检查此开关） |
| `external.http.port` | HTTP 监听端口（默认 `8080`，GUI「外部入口」页可修改）。**须为 1~65535 的纯数字**，非法值（如 `abc`）回落 8080 并打印告警 |
| `external.http.bind` | HTTP 绑定地址（默认 `127.0.0.1`，仅本机）。**非回环值必须配置访问令牌**，否则拒绝启动 |
| `external.http.token` | HTTP 访问令牌（≥8 位）。传参优先级：`--token-file` > 环境变量 `OCR_QF_HTTP_TOKEN` > `--token` > 本配置项。前两者不会把令牌暴露于进程命令行，详见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.1 |

其余键（`translate.*` 各后端参数、`ai.api_url` / `ai.api_key` / `ai.model`）见 [`config.ini`](config.ini) 逐行注释。

## 文档

| 文档 | 内容 |
|---|---|
| [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) | **主使用文档**：四种形态（GUI/CLI/HTTP/DLL）同等深度的完整使用指南 + 统一约定 + 构建部署 + 性能对比 |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | **架构文档**：分层设计、GUI 模块拆分、数据流、线程模型、关键常量 |
| [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) | **API 参考**：HTTP 路由 / DLL 纯 C ABI / CLI 参数的完整契约、错误码、响应 JSON 字段表 |
| [`docs/TESTING.md`](docs/TESTING.md) | **测试文档**：单元测试清单、`ctest` 构建与运行方式、CI 覆盖范围与已知缺口 |
| [`docs/decisions-engine-path.md`](docs/decisions-engine-path.md) | 决策记录：引擎路径存「原始相对值」，仅在真正使用时解析 |
| [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md) | **开发指南**：仓库布局 / 构建 / 测试 / 提交约定 / 已知坑 |
| [`docs/decisions-capture-capability.md`](docs/decisions-capture-capability.md) | 决策记录：无头抓屏能力接入 |
| [`docs/decisions-memory-creep.md`](docs/decisions-memory-creep.md) | 决策记录：GUI 逐流内存爬升定性（碎片 / arena 饱和型次线性增长） |
| [`engines/onnx/README.md`](engines/onnx/README.md) | Onnx 引擎说明（设计、依赖、det/rec 管线、分块检测、二次识别、性能、验证） |
| [`PACKAGING.md`](PACKAGING.md) | **发布打包清单**（面向开发者）：包结构、config 生成规则、必须剔除的文件、构建命令与发布自检 |
