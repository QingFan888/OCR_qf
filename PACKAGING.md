# OCR_qf 发布包打包清单

> 本文件是**打包操作手册**，不是用户文档。每次发布前照着执行，避免重犯 v1.0.2 的问题。
> 面向：发布执行者（开发者本人）。
>
> 放在仓库根目录而非 `release/`：`release/` 在 `.gitignore` 里，放那里不会入库、换机就丢。

---

## 0. 前置条件

- [ ] **CI 已通过**：去 GitHub Actions 确认最新一次 run 是绿的。CI 挂了说明有编译或测试问题，**不要发布**。
- [ ] 本地全量构建通过：零编译错误、零 `/W4` 警告。
- [ ] `ctest` 全部通过（当前 20/20；数量随新增测试目标增长，以 `ctest` 实际输出为准）。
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
│   ├── icon.ico                  # exe/托盘图标源（与 assets/icons/icon.ico 同源，见 §6）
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
│   ├── DEVELOPMENT.md            # 开发指南：仓库布局/构建/测试/提交约定/已知坑
│   ├── decisions-capture-capability.md  # 决策记录：无头抓屏能力接入
│   ├── decisions-engine-path.md
│   ├── decisions-memory-creep.md  # 决策记录：GUI 逐流内存爬升定性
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
2. **确认 `engine=Onnx`**（2026-12-09 起 example 默认已是 Onnx，通常无需手改）。
   - 历史背景：tiny / paddle 两条路线已于 2026-12-09 从代码中移除，
     `config.example.ini` 默认 `engine=Onnx`，不再存在「example 默认 Tiny 需手改」的问题。
   - 旧 config.ini 里残留的 `engine=Tiny` / `engine=Paddle` 会被加载逻辑静默回落为 Onnx，
     不会导致启动失败；但打包前仍建议回读确认。
3. 其余键保持 example 默认值（`paths.tiny_*` / `paths.paddle_*` / `paths.venv_python`
   键已随路线移除，example 中不再存在）。
4. **确认 AI / 翻译卡的三件套是 example 占位值**（`ai.api_url`、`ai.api_key`、`ai.model`，
   以及 `translate.online_api_*` / `translate.local_http_*`）：本地调试时 GUI「保存设置」会
   **整份重写 `config.ini`**，把调试用的 URL / Key / 模型名写进去；从 `build/` 直接拷 `config.ini`
   就会连这些一起带进包里。占位值应为 `http://localhost:11434/v1/chat/completions` + 空 key +
   `qwen2.5:7b`（见 `config.example.ini`）。

校验一（机器路径）：`grep -E "E:/|C:/|D:/" config.ini` 应**零命中**，且 `grep -n "^engine"` 显示 `engine=Onnx`。

校验二（**本机 AI 配置**，防调试配置随包发布）：

```bash
# ① 本机端口特征：文档/配置里不应出现「指向本机端口的 chat/completions 地址」。
#    合法占位值是 localhost:11434（Ollama 默认口），命中即为本机调试配置泄漏。
grep -rnE ":(808[0-9]|8081|8082)/v1/chat/completions" --include="*.ini" --include="*.md" . | grep -v "^./build/"
#    期望零输出。QuickStart.md 里的 localhost:8080/v1/chat/completions 是**用户自测示例**，
#    若将来改了那处示例，这条会跟着报，属正常，按实际情况判断即可。

# ② 模型名特征：example 占位模型是 qwen2.5:7b，任何**其他** qwen* 型号都应视为本机配置残留。
grep -rniE "qwen" --include="*.ini" --include="*.md" . | grep -viE "qwen2\.5|qwen-vl"
#    期望零输出。
```

> **不要**把 `127\.0\.0\.1|localhost:[0-9]{4,5}` 并进上面这些——`127.0.0.1` 是 `external.http.bind`
> 的**默认绑定地址**，在 `config.example.ini`、`docs/API_REFERENCE.md`、`docs/USAGE_GUIDE.md`、
> `CHANGELOG.md` 里有几十处**合法**命中（2026-12-10 实测裸跑 59 处命中，全是噪音），
> 并进同一条命令会让这条校验永远红着、失去信号价值。所以端口特征只匹配**具体值 + `/v1/` 路径**，
> 而不是任意回环地址。

> **教训（2026-12-10）**：`CHANGELOG.md` 与 `engines/ai/ai_engine.cpp` 的注释里曾写明本地
> 推理模型的具体名称与服务端标识，而 CHANGELOG **在发布清单 §1 里随包发**，源码也会公开仓库——
> 等于把本机调试环境信息带进了公开产物。两处已改为「本地部署的推理型视觉模型」这类描述。
> **规则：文档与注释里不写具体模型名 / 服务商标识 / 本机端口**，需要举例时用 example 占位值。
> 另注意：本文件自身的校验命令含特征串，跑 ① ② 时会命中本文件——**看结果时忽略 `./PACKAGING.md` 行**。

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
| `assets/models/**/inference.*` | `inference.json` / `inference.pdiparams` / `inference.yml` 是 **PaddlePaddle 框架专属**文件。onnx 引擎只读 `det.onnx` / `rec.onnx`。这些文件是死重量，已于 2026-12-09 从仓库删除（模型目录现仅保留 `det.onnx` / `rec.onnx`）。 |
| `engines/` 整个目录 | 按既定规则：发布包只含 onnx 引擎（2026-12-09 起 tiny / paddle 路线已从代码移除，仓库内 `engines/` 只剩 onnx / ai / translate）。 |
| `runtime/` | 773MB 内置 Python 运行时，不入库也不随包发（2026-12-09 起 tiny 路线移除，`runtime/python` 已从仓库删除）。 |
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

> 注意：`OCR_qf.exe` 的 POST_BUILD 会自动把 `assets/fonts/msyh.ttc` 与 `assets/models/`（默认 ONNX 模型）拷到 `build/assets/`。
> `assets/` 下其余文件（Font Awesome、icon.png 等）由 SDK 的 `eui_neo_copy_assets` 自动拷贝。

### 4.1 一键 install（B4，2026-12-15）

CMakeLists 末尾已加 `install()` 规则，`cmake --install` 可直接产出 §1 的包布局：

```bash
MSYS2_ARG_CONV_EXCL="*" cmake --install . --prefix "../OCR_qf-v1.0.6-win64"
```

装进去的：四个产物（OCR_qf.exe / ocr_qf_cli.exe / ocr_qf_http.exe / ocr_qf_api.dll+.lib）、运行时 dll（opencv / onnxruntime，探测到才装）、assets（msyh.ttc / icon.png / icon.ico / models/）、顶层文档（README / QuickStart / CHANGELOG / PACKAGING / LICENSE / config.example.ini）、docs/ 整目录。

**install() 填不了的三处缺口**（仍需手动补，见 §1/§2）：
- **Font Awesome 7 Free-Solid-900.otf**：由 SDK `eui_neo_copy_assets` 拷进 `build/`，仓库 `assets/` 里没有 → 打包时从 `build/assets/` 取。
- **config.ini**：打包时由 `config.example.ini` 生成（§2），install() 只装 example。
- **msvcp140.dll / vcruntime140.dll**：VC++ 运行时 redist，不在 `build/` → 手动补。

> `ocr_qf_bench` 不进包（§1 未列），故 install() 不装它。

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
- [ ] **本机 AI 配置零泄漏**（在**包目录**跑，扫的是最终产物；命令与判读口径见 §2 校验二）：
      ```bash
      grep -rnE ":(808[0-9]|8081|8082)/v1/chat/completions" --include="*.ini" --include="*.md" .
      grep -rniE "qwen" --include="*.ini" --include="*.md" . | grep -viE "qwen2\.5|qwen-vl"
      grep -nE "^ai\.(api_url|api_key|model)|^translate\.(online_api|local_http)_(url|key|model)" config.ini
      ```
      前两条应**零输出**（若命中 `./PACKAGING.md` 行，那是本文件里的校验命令自身，忽略）；
      第三条应只剩 example 占位值（`localhost:11434` + 空 key + `qwen2.5:7b`），
      **不应出现** `127.0.0.1` 或本机调试端口。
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
