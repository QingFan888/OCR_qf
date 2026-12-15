# OCR_qf 开发指南

> 面向改代码的人：仓库布局、构建、测试、提交约定与已知坑。
> 用户向文档见 [`README.md`](../README.md) 与 [`USAGE_GUIDE.md`](USAGE_GUIDE.md)；接口契约见 [`API_REFERENCE.md`](API_REFERENCE.md)；模块与数据流见 [`ARCHITECTURE.md`](ARCHITECTURE.md)；逐测试说明见 [`TESTING.md`](TESTING.md)。

---

## 1. 仓库布局

| 目录 | 职责 |
|---|---|
| `app/` | GUI（EUI-NEO）：入口（`launcher.cpp` 统一分发 --cli / --http）、主窗口、截图覆盖窗、托盘、单实例控制、`ui/` 页面、诊断日志单 writer（`diag_log.hpp`，见 §5）。**只放 GUI 源** |
| `core/` | 无 UI 依赖的共用层：类型（`types.hpp`）、引擎注册表（`ocr_engine.hpp`）、session、翻译、配置工具；`screen_grab/` 为无头抓屏子库（静态库 `ocr_qf_screen_grab`） |
| `engines/` | OCR 引擎实现（`onnx/` ORT 动态加载、`ai/` VLM 复核）与翻译（`translate/`）；`onnx/deps/` vendored OpenCV 头 + pyclipper 源码；`onnx/runtime/` 运行时 dll（不入库） |
| `config/` | `AppConfig` 与 config.ini 读写；版本号 `kAppVersion` 亦在此 |
| `cli/` `http/` `dll/` `bench/` | 四个外壳形态：命令行 / HTTP 服务 / DLL / 性能基准，共享 `core/` + `engines/`（CMake 源集合 `OCRQF_SHELL_SOURCES`） |
| `tests/` | 测试（2026-12-13 起不再混居 `app/`）：`unit/` 20 个纯逻辑单元测试（ctest 回归）；`interactive/` 3 个截图管线交互测试（需桌面会话，手动跑） |
| `tools/` | 测试图 / 模型输入生成器（`make_*`）、AI 复核实测工具（`test_ai_refine.cpp`）、辅助脚本（`*.py`） |
| `assets/` | 字体、图标、默认模型（`models/`） |
| `docs/` | 本文档、架构 / 测试 / 用法 / API 文档、ADR（`decisions-*.md`） |

新文件落位约定：

- 单元测试 → `tests/unit/<name>_test.cpp`，并在 `CMakeLists.txt` 单元测试块用 `ocr_qf_add_test(<name>_test ...)` 注册（SOURCES 追加被测实现；ctest 名 = 去掉 `_test` 后缀自动注册）；
- 交互测试（依赖真实屏幕 / 消息循环）→ `tests/interactive/<name>_test.cpp`，用 `ocr_qf_add_interactive_test(<name>_test)` 注册——不进 ctest、不进 `tests` 聚合目标；助手已链 `ocr_qf_screen_grab`（`app/screen_capture.cpp` 调用 `grab::regionToBmp` / `grab::grabFullScreen`，缺链会 LNK2019，2026-12-15 修复），新交互测试无需另加；
- 图片生成器 → `tools/make_*.cpp` + `CMakeLists.txt` 显式目标；
- ADR（`docs/decisions-*.md`）是历史记录：文中测试 / 源路径反映写作时位置，迁移后不回改。

## 2. 构建

环境要求与基础命令见 [`README.md`](../README.md)「构建」节（vcvars64 + `MSYS2_ARG_CONV_EXCL=*` + `-DCMAKE_CXX_FLAGS="/MD /EHsc"`；GUI 目标另需 EUI-NEO v0.6.7 SDK，`-DEUI_NEO_DIR=...` 指定，`-DOCRQF_BUILD_GUI=OFF` 可完全绕开）。

常用目标：

- `OCR_qf`（GUI）、`ocr_qf_cli`、`ocr_qf_http`、`ocr_qf_api`、`ocr_qf_dll_test`、`ocr_qf_bench`；
- `tests` —— 一次编译全部 20 个测试可执行文件（CI 用同一目标）；
- `test_ai_refine`（AI 复核无人值守实测）、`make_lowcontrast_img` / `make_repeat_test_img` 等生成器；
- 交互测试 exe（`capture_test` / `capture_cancel_test` / `capture_phys_test`）按需单独构建。

缺省构建类型 Release（`CMakeLists.txt` P2-2 兜底）。

> **rc.exe 坑（Git Bash）**：Git Bash 下 CMake 生成的 `rules.ninja` 找不到 `rc.exe`（cmd 子进程 PATH 问题），`build/CMakeFiles/rules.ninja` 中的 rc 路径曾需手工改为完整路径。在 vcvars 环境里构建通常能直接找到 `rc.exe`；若仍失败，重改一次即可（重新 configure 后会复原）。

## 3. 测试

逐测试说明、断言数与判定标准见 [`TESTING.md`](TESTING.md)。速览：

- 本地（`engines/onnx/runtime/` dll 齐全）：`cmake --build build --target tests`，然后在 `build/` 下 `ctest --output-on-failure` → **20/20**；
- CI（无 dll，`-DOCRQF_BUILD_GUI=OFF`）：ctest 注册 18 项——`session_json` / `enhance_crop` 两个 OpenCV 测试条件跳过（configure 探测 dll，见 `CMakeLists.txt` 的 `RUNTIME_DLL` 机制）；
- 交互测试手动跑：`tests/interactive/` 三个（capture / capture_cancel / capture_phys），需真实桌面会话；`capture_phys_test` 在 build 目录生成 `capture_phys_out.bmp`，供 `ocr_qf_dll_test` 的真实 OCR 用例消费；
- `screen_grab_test` 的实机用例（findWindowRect / grabFullScreen / grabScreenRegion）无桌面会话时打印 SKIP 不计失败，纯函数部分任意机器可跑；
- GUI 改动后的冒烟：启动 `OCR_qf.exe`（截图识别 + 检查警示横幅/分段渲染），或设环境变量 `OCRQF_SELFTEST=1` 跑启动自检（通过退出码 0）。

## 4. 提交约定

- Conventional commits（`feat` / `fix` / `refactor` / `docs` / `chore` ...），与 git 历史一致；
- 版本号三处同步：`config/app_config.hpp` 的 `kAppVersion`、`CHANGELOG.md`（`[未发布]` → 版本节）、git tag；
- `git push` 前先取得明确同意（仓库协作约定；本地 commit 不受限）。

## 5. 已知坑

- 运行时 dll（`opencv_world455.dll` / `onnxruntime.dll` / `onnxruntime_providers_shared.dll`）不入库：首次克隆后缺失时，configure 跳过两个 OpenCV 测试的 ctest 注册与 dll 部署（见 `TESTING.md` §3.1「首次克隆必读」）；
- `config.ini` 不入库（含密钥），样例为 `config.example.ini`；
- GUI 目标不参与 CI 回归（EUI-NEO 二进制 SDK 约 28MB、仓库外无公开下载地址）——`app/` 下编译错误只有本地全量构建能抓，GUI 行为须手动冒烟；
- `clipper.cpp`（pyclipper 第三方）单独设了 `/wd4828;/wd4456`（非 UTF-8 注释 + C4456），勿删；
- 接入新引擎两步：见 `CMakeLists.txt` 顶部「引擎注册表说明」与 `core/ocr_engine.hpp` 头注——含 `kEngineNames` 名字表（`core/session.hpp` 与 `app/ui/ui_names.hpp` 两处）与 `session_json_test` 用例 6 的「名字表项数 == 枚举项数」契约断言守护；
- 设置页 / 单实例等「逻辑从头文件抽出」的纯函数（`app/ui/settings_input.hpp`、`app/instance_control.hpp`、`app/ui/status_layout.hpp`）是为脱离 EUI-NEO 测试而存在——改这些头文件时记得对应测试。
- 中文 locale 下 ninja **不跟踪头文件依赖**：CMake 写入 `build/CMakeFiles/rules.ninja` 的 `msvc_deps_prefix` 是 cl `/showIncludes` 前缀（`注意: 包含文件:`）的乱码捕获，永不匹配 → `.ninja.deps` 全仓为零；只改头文件（如 `kAppVersion`）后 `cmake --build` 报 `ninja: no work to do`，exe/dll 留旧常量（2026-12-13 v1.0.6 发版时 UI 仍显示 1.0.5 即此因）。对策：touch 包含该头的源文件，或删 `build/` 重配；重编后用 `ocr_qf_cli.exe --version` 等验证常量确实进二进制。
- 诊断日志单 writer（B5 归一，2026-12-15）：`app/diag_log.hpp` 的 `diag::dlog` / `diag::log` / `diag::logFormat` 是全项目诊断日志唯一入口（开关状态与 2MB 轮转常量在 `core/diag_switch.hpp`，跨层共享、无 Win32 依赖）；`engines/onnx/ort_refine.cpp` 的 `refineDiagLog` 已改为转发 `diag::dlog`，不再自带 fopen/轮转。新增诊断日志调用点用这三个函数，勿开第二套 writer；开关由 `diag.enabled` 配置键控制（默认关，见 `config.example.ini`）。