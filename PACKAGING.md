# OCR_qf 发布包打包清单

> 本文件是**打包操作手册**，不是用户文档。每次发布前照着执行，避免重犯 v1.0.2 的问题。
> 面向：发布执行者（开发者本人）。
>
> 放在仓库根目录而非 `release/`：`release/` 在 `.gitignore` 里，放那里不会入库、换机就丢。

---

## 0. 前置条件

- [ ] **CI 已通过**：去 GitHub Actions 确认最新一次 run 是绿的。CI 挂了说明有编译或测试问题，**不要发布**。
- [ ] 本地全量构建通过：零编译错误、零 `/W4` 警告。
- [ ] `ctest` 全部通过（当前 14/14；数量随新增测试目标增长，以 `ctest` 实际输出为准）。
- [ ] 工作区干净（`git status` 无未提交改动），`kAppVersion` 与要发布的版本号一致。

---

## 1. 包结构

```
OCR_qf-vX.Y.Z-win64/
├── OCR_qf.exe                    # GUI（2.9MB）
├── ocr_qf_cli.exe                # CLI
├── ocr_qf_http.exe               # HTTP 服务
├── ocr_qf_api.dll                # DLL 接口
├── ocr_qf_api.lib                # DLL 导入库
├── onnxruntime.dll               # 21MB
├── onnxruntime_providers_shared.dll
├── opencv_world455.dll           # 41MB
├── msvcp140.dll                  # VC++ 运行时，**不在 build/ 里**，
├── msvcp140_1.dll               # 从 VS Redist 拷：
├── vcruntime140.dll              # <VS>/VC/Redist/MSVC/<ver>/x64/Microsoft.VC145.CRT/
├── vcruntime140_1.dll
├── assets/
│   ├── msyh.ttc                  # 19MB，微软雅黑（GUI 默认字体）
│   ├── Font Awesome 7 Free-Solid-900.otf   # 408KB，图标字体
│   ├── icon.png                  # 窗口 + 托盘图标
│   └── models/
│       └── PP-OCRv6_tiny/
│           ├── det/det.onnx
│           └── rec/rec.onnx
├── config.ini                    # 从 config.example.ini 生成，见 §2
├── README.md
├── QuickStart.md
├── CHANGELOG.md
├── PACKAGING.md                  # 本文件（README 文档索引引用它，缺了是死链）
├── docs/                         # **必带**，见下方说明
│   ├── USAGE_GUIDE.md            # 主使用文档
│   ├── ARCHITECTURE.md
│   ├── API_REFERENCE.md
│   ├── TESTING.md
│   ├── decisions-engine-path.md
│   └── engines/onnx/README.md    # docs 内相对链接指向它
└── LICENSE
```

> **`docs/` 必须随包**（约 160KB）：`README.md` 与 `QuickStart.md` 里十几处「详见 `docs/USAGE_GUIDE.md`」
> 的深链都指向这个目录，不带就是一堆死链。
>
> **唯一需要改链接的地方**：仓库里 `docs/*.md` 有 4 处指向 `../engines/onnx/README.md`
> （仓库内成立），但发布包**不发 `engines/`**（见 §3），照搬即死链。打包时把
> `engines/onnx/README.md` 复制为 `docs/ONNX_ENGINE.md`，并把这 4 处的链接与显示文本
> 改成 `ONNX_ENGINE.md` / `docs/ONNX_ENGINE.md`。`../QuickStart.md` 在包内天然成立，不用动。
> 具体位置：`docs/ARCHITECTURE.md:6`、`docs/TESTING.md:130`、`docs/USAGE_GUIDE.md:5` 与 `:831`、
> 以及 `README.md` 文档索引表里那一行。
>
> 打包后用 §6 的死链自查命令确认全部落地。

**预估体积**：约 85MB（opencv 41M + onnxruntime 21M + 雅黑 19M + 模型 12M + 可执行 6M）。

---

## 2. config.ini 生成规则（⚠️ 最容易出错的一步）

**不要直接拷工作区的 `config.ini`**——它含机器专属绝对路径（如 `E:/Functional/ppocr_venv/...`），换机即失效，而且暴露本机目录结构。

正确做法：

1. 从仓库的 `config.example.ini` 复制（该文件已确认无盘符路径）。
2. **手工改 `engine=Onnx`**。
   - `config.example.ini` 第 5 行是 `engine=Tiny`，但 **Tiny 引擎依赖 `runtime/python/`（773MB，不入库）**。
   - 不改的话用户双击 exe 会走到 tiny 引擎 → 找不到解释器 → 启动失败。
   - v1.0.2 包能用恰恰是因为有人手工改过这一步，**不能靠记性，必须写进清单**。
   - **[踩坑 2026-12-08]** 该文件写法是 `engine=Tiny`（**等号两边无空格**）。
     若照搬 `sed 's/engine = Paddle/engine = Onnx/'` 这种带空格的模板，**匹配不上、静默不生效**，
     包里就留着 `engine=Tiny`。正确写法：`sed -i 's/^engine=.*/engine=Onnx/' config.ini`，
     改完必须 `grep -n "^engine" config.ini` 回读确认。
3. `paths.venv_python` 留空（onnx 引擎不需要 Python）。
4. 其余键保持 example 默认值。

校验：`grep -E "E:/|C:/|D:/" config.ini` 应**零命中**，且 `grep -n "^engine"` 显示 `engine=Onnx`。

`paths.onnx_model_dir=assets/models/PP-OCRv6_tiny` 保持 example 里的相对值即可——
`session.cpp:77` / `ui_state.cpp:79` 会在真正使用时经 `cli::resolvePath(baseDir, ...)` 相对 exe 目录解析，
存绝对路径反而是 v1.0.2 那类换机失效问题的来源。

---

## 3. 必须剔除的文件（v1.0.2 踩过的坑）

| 文件 | 原因 |
|---|---|
| `*_diagnose.log` / `*.log.1` | 运行时诊断日志，v1.0.2 包里误带了一个 7.6KB 的。程序运行时会在 exe 同目录生成，打包前必须删。 |
| `JingNanJunJunTi-*.ttf`、`YouSheBiaoTiHei-*.ttf` | 已弃用的艺术字体（`app/main.cpp:211` 注释明确「观感突兀，弃用」），现用微软雅黑。v1.0.2 包带了 3.4MB 无用字体。 |
| `assets/music/`、`assets/shaders/` | SDK 示例资源（mp3 + shadertoy），应用代码零引用（已 grep 确认）。v1.0.2 没带，保持一致。 |
| `assets/models/**/inference.*` | `inference.json` / `inference.pdiparams` / `inference.yml` 是 **PaddlePaddle 框架专属**文件。onnx 引擎只读 `det.onnx` / `rec.onnx`（`ort_engine.cpp:276-277`）。paddle 引擎不随包发，这些文件是死重量（约 8MB）。 |
| `engines/` 整个目录 | 按既定规则：发布包只含 onnx 引擎。paddle（308MB）/ tiny 需从源码构建。 |
| `runtime/` | 773MB 内置 Python 运行时，不入库也不随包发。 |
| `*_test.exe` | 测试可执行文件，不属于发布产物。 |

---

## 4. 构建命令（rc.exe 沙箱限制）

本地 `cmake --build` 会因 `rc.exe` 找不到而报 `LNK1158`。**每次重新 configure 后都要修 `rules.ninja`**：

```bash
cd build
# rc.exe 不在 MSVC 目录，实际在 Windows SDK 里
sed -i 's|--rc=rc |--rc="C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/rc.exe" |g' CMakeFiles/rules.ninja
```

然后构建：

```bash
export PATH="/c/Program Files/CMake/bin:$PATH"
MSVC="E:/Functional/Microsoft Visual Studio/Insiders/VC/Tools/MSVC/14.51.36231"
SDK="C:/Program Files (x86)/Windows Kits/10"; VER="10.0.26100.0"
export INCLUDE="$MSVC/include;$SDK/Include/$VER/ucrt;$SDK/Include/$VER/um;$SDK/Include/$VER/shared"
export LIB="$MSVC/lib/x64;$SDK/Lib/$VER/ucrt/x64;$SDK/Lib/$VER/um/x64"

MSYS2_ARG_CONV_EXCL="*" cmake --build . --target tests          # 全部测试目标
MSYS2_ARG_CONV_EXCL="*" ctest --output-on-failure               # 跑测试
MSYS2_ARG_CONV_EXCL="*" cmake --build . --target OCR_qf ocr_qf_cli ocr_qf_http ocr_qf_api ocr_qf_bench
```

> 注意：`OCR_qf.exe` 的 POST_BUILD 会自动把 `assets/fonts/msyh.ttc` 拷到 `build/assets/`。
> `assets/` 下其余文件（Font Awesome、icon.png 等）由 SDK 的 `eui_neo_copy_assets` 自动拷贝。

---

## 5. 发布产物

1. 打包为 `OCR_qf-vX.Y.Z-win64.zip`（**用 zip，不用 7z**——目标用户未必装 7-Zip）。
2. 计算 SHA256：
   ```bash
   certutil -hashfile OCR_qf-vX.Y.Z-win64.zip SHA256
   ```
   写进 Release 正文的「文件校验」小节。
3. 打 annotated tag：
   ```bash
   git tag -a vX.Y.Z -m "OCR_qf vX.Y.Z：<一行要点>"
   ```
   （v1.0.0 / v1.0.2 是 lightweight tag，v1.0.1 是 annotated——**统一用 annotated**，带说明便于 `git describe`。）
4. 创建 GitHub Release，附 zip，正文见 `RELEASE_TEMPLATE.md`。

---

## 6. 发布后自检

- [ ] **死链自查**：包内所有 `.md` 的相对链接目标都能落地：
      ```bash
      cd OCR_qf-vX.Y.Z-win64
      grep -ohE "\]\([^)#]+\.md[^)]*\)" README.md QuickStart.md docs/*.md | sed 's/.*](//;s/)$//' | sort -u
      # 逐条确认对应文件存在（注意 docs/ 内部的 ../ 是相对该文件所在目录）
      ```
      一条命令版（零输出即通过）：
      ```bash
      for f in *.md docs/*.md; do d=$(dirname "$f")
        grep -o '](\([^)#]*\.md\))' "$f" 2>/dev/null | sed 's/](//;s/)//' | while read -r l; do
          case "$l" in http*) continue;; esac
          [ -f "$d/$l" ] || echo "死链: $f -> $l"; done; done
      ```
- [ ] **禁止项零命中**：
      ```bash
      find . \( -name "*.log" -o -name "*_test.exe" -o -name "inference.*" -o -name "*.ttf" \) \
        -o -type d \( -name engines -o -name runtime \)
      ```
- [ ] **exe 内嵌图标已生效**：解析 PE 的 `.rsrc` 段虚拟大小，嵌了图标应为几百 KB
      （与 `assets/icon.ico` 同量级），没嵌只剩几 KB 空壳。**不要**用「exe 里能搜到
      `ICON` 字样」当证据——那是误判来源。
- [ ] **包内图标与仓库源同源**：`assets/icon.ico` 的 MD5 应与 `assets/icons/icon.ico` 一致
      （两者不同源会导致托盘静默用错图，见 §1 图标说明）。
- [ ] 解压到**不含中文和空格**的路径，双击 `OCR_qf.exe` 能起来。
- [ ] 识别一张图，确认 onnx 引擎工作（默认引擎应为 Onnx，不是 Tiny）。
- [ ] **三处图标肉眼核对**：资源管理器、任务栏/标题栏、系统托盘均显示新图标。
      若某处仍是默认图，先清 Windows 图标缓存（`ie4uinit -show`）再下结论。
- [ ] 确认 exe 同目录**没有**生成 `OCR_qf_diagnose.log`（除非 `diag.enabled=1`）。
- [ ] 确认 `config.ini` 里没有本机路径。

---

## 附：历史教训

**v1.0.2 包的三个问题**（该包已删除，此处仅留档防再犯）：

1. 误带 `OCR_qf_diagnose.log`（7.6KB 运行时日志）。
2. `config.ini` 泄漏本机绝对路径 `E:/Functional/ppocr_venv/Scripts/python.exe`。
3. 带了两个已弃用的艺术字体（3.4MB）。

根因：**打包时直接拷了工作区目录再手工删**，而不是从干净来源按清单组装。
改进：本清单即为此而写；下次发布从 `build/` + 仓库文档重新组装，不复用旧包目录。