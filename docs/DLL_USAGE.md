# OCR_qf 任务3：DLL 动态链接库（`ocr_qf_api.dll`）使用说明

> 本文档只覆盖**任务3**（DLL 动态链接库）。任务1（CLI）见 `docs/CLI_USAGE.md`，任务2（HTTP API）见 `docs/HTTP_API_USAGE.md`。三项全部完成后合并整理。
>
> 代码位置：`dll/ocr_qf_api.hpp`（接口）、`dll/ocr_qf_dll.cpp`（实现）、`dll/test_dll.cpp`（验证宿主）
> 构建产物：`build/ocr_qf_api.dll`（约 182 KB）、`build/ocr_qf_dll_test.exe`（验证用宿主）

---

## 1. 设计定位

`ocr_qf_api.dll` 是一个**独立于 GUI** 的动态链接库，复用 `core / engines` 的 OCR + 翻译能力，导出**纯 C ABI**——任何语言（C/C++/C#/Python ctypes/.NET P/Invoke）都能调用，无需 C++ 运行时依赖（运行时 DLL 随 DLL 一起部署）。

```
OCR_qf.exe（GUI）：  core + engines + app/main.cpp + EUI-NEO
ocr_qf_cli.exe：    core + engines   ← 一次性进程
ocr_qf_http.exe：   core + engines   ← 常驻独立服务
ocr_qf_api.dll：    core + engines   ← 内嵌到宿主进程
```

**与 CLI / HTTP 的核心区别：宿主进程内嵌。**

| 对比项 | CLI | HTTP | DLL |
|---|---|---|---|
| 部署形态 | 独立 exe | 独立服务进程 | 宿主进程内链接/加载 |
| 引擎生命周期 | 每次调用重新 start/stop | 服务常驻，跨请求复用 | 宿主进程内常驻（init→shutdown 之间） |
| 调用方式 | `subprocess` 起进程 | HTTP 请求 | 函数调用 |
| 跨语言 | 仅子进程 | 任意语言（HTTP） | 任意语言（C ABI / ctypes / P/Invoke） |
| 进程崩溃风险 | 相互独立 | 相互独立 | DLL 异常会影响宿主（已用互斥锁 + 错误码防护） |
| 部署 | exe + 运行时 | exe + 运行时 | dll + `vcruntime140.dll`/`msvcp140.dll` + 运行时 |

### 接口设计要点

- **纯 C 接口**（`extern "C"` + `__declspec(dllexport)`）：避免 C++ 名字修饰，任何语言可链接。
- **引擎常驻**：`ocr_qf_init` 后 OCR 引擎懒加载并常驻；首次 OCR 约 0.3–10s（onnx 约 0.3s 冷启动，tiny 约 2–5s，paddle 约 3–10s），之后复用（实测热调用 0.06s）。
- **线程安全**：内部 `std::mutex` 保护引擎与全局配置；每个调用取 `g_cfg` 本地副本，多线程调用同一 DLL 安全。
- **结果 JSON**：与 CLI / HTTP 输出字段一致（`original_text` / `blocks` / `confidence` / `translated_text` / `translation_ok` / `translation_error` / `ocr_ms` / …），调用方统一 `json.loads`。
- **返回值即错误码**（与 CLI 退出码体系一致），`ocr_qf_last_error()` 取错误描述。
- **路径约定**：相对路径按 **DLL 所在目录** 解析（`DllMain` 捕获 DLL 模块句柄，非 `GetModuleHandle(nullptr)` 的宿主 exe 句柄）；DLL 需与 `runtime/python`、`engines/`、`assets/models/`、`config.ini` 同目录。

---

## 2. 导出函数签名（`dll/ocr_qf_api.hpp`）

### 错误码宏

| 宏 | 值 | 含义 |
|---|---|---|
| `OQR_OK` | 0 | 成功 |
| `OQR_ERR_PARAM` | 2 | 参数错误（空指针、缓冲区过小、未初始化） |
| `OQR_ERR_ENGINE` | 4 | OCR 引擎启动失败 |
| `OQR_ERR_OCR` | 5 | OCR 识别失败 |
| `OQR_ERR_TRANSLATE` | 6 | 翻译失败（识别 JSON 仍写入 out） |
| `OQR_ERR_INPUT` | 7 | 输入读取失败（文件不存在等） |

### 函数签名

```c
// ── 生命周期 ──
int  ocr_qf_init(const char* config_path);
// 加载配置并准备引擎上下文。config_path 为 NULL 时读 DLL 目录的 config.ini。
// 成功返回 0；config.ini 缺失时用内置默认路径（仍返回 0）。

void ocr_qf_shutdown(void);
// 释放引擎与全部资源。可重复调用（未初始化时空操作）。

// ── OCR ──
int  ocr_qf_ocr_image(const unsigned char* data, size_t data_len,
                      int do_translate, const char* target_lang,
                      char* out, size_t out_size, size_t* out_len);
// 识别图片字节（PNG/BMP）。do_translate 非 0 时附带翻译；
// target_lang 为 NULL/"" 时用配置默认。
// out 写入 UTF-8 JSON（无 NUL 结尾），*out_len 返回 JSON 实际长度
//（可能大于 out_size，此时 out 截断，按 out_size 读取）。

int  ocr_qf_ocr_file(const char* path, int do_translate, const char* target_lang,
                     char* out, size_t out_size, size_t* out_len);
// 便捷封装：读文件并识别；相对路径按 DLL 目录解析。文件读取失败返回 7。

// ── 翻译 ──
int  ocr_qf_translate(const char* text, const char* src_lang, const char* tgt_lang,
                      char* out, size_t out_size, size_t* out_len);
// 纯文本翻译；src/tgt 为 NULL/"" 时用配置默认。失败返回 6，详情见 ocr_qf_last_error()。

// ── 杂项 ──
int  ocr_qf_version(char* out, size_t out_size);
// 版本 JSON，如 {"tool":"ocr_qf_dll","version":"1.0.0"}。

const char* ocr_qf_last_error(void);
// 最近一次错误描述（UTF-8）。指针仅在下次调用前有效，需自行拷贝。
```

### 返回值约定（所有函数）

| 返回值 | 说明 |
|---|---|
| `0` | 成功，out 中有完整 JSON |
| `2` | 参数错误（未 init / 空指针 / 空缓冲区 / 空文本） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败——**识别 JSON 仍完整写入 out**，`translation_ok:false` + `translation_error`（调用方可降级处理） |
| `7` | 输入读取失败（文件不存在 / 图片数据为空） |

### 成功 JSON 字段（OCR 类）

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 恒为 `true`（成功路径） |
| `engine` | string | 所用 OCR 引擎 |
| `translate_backend` | string | 所用翻译后端 |
| `original_text` | string | 识别文本（块间换行拼接） |
| `blocks` | array | `[{text, confidence, box:[x,y,w,h]}, ...]` |
| `has_confidence` | bool | 是否有置信度 |
| `confidence` | number | 各块置信度均值 |
| `translated_text` | string | 译文（未翻译/失败时为空串） |
| `translation_ok` | bool | 翻译是否成功 |
| `translation_error` | string | 翻译失败原因（成功时为空串） |
| `ocr_ms` / `translate_ms` / `total_ms` | number | 耗时（不含引擎启动） |
| `timestamp` | string | 本地 ISO 8601 |

翻译类（`ocr_qf_translate`）：`ok` / `backend` / `original_text` / `translated_text` / `source_lang` / `target_lang` / `translate_ms`。

---

## 3. 优缺点

### 好处

| 好处 | 说明 |
|---|---|
| **进程内调用，零 IPC 开销** | 直接函数调用，无子进程 fork、无 HTTP 序列化/网络往返；单次热调用实测 0.06s。 |
| **引擎常驻在宿主进程** | `init` 后引擎常驻，首次 OCR 2–10s，之后复用；宿主生命周期内无重复加载。 |
| **跨语言** | C ABI 导出，C/C++（静态/动态链接）、Python `ctypes`、C# `P/Invoke`、.NET、Java JNI 均可调用。 |
| **宿主控制生命周期** | 由宿主决定何时 `init` / `shutdown`，无需守护进程、无需端口管理。 |
| **线程安全** | 引擎 + 配置互斥保护，每个调用用配置本地副本；多线程宿主（如 GUI 消息循环 + 工作线程）可安全调用。 |
| **轻量** | DLL 仅约 182 KB，不携带 EUI-NEO/GUI 资源。 |
| **错误码规范** | 0/2/4/5/6/7 与 CLI 退出码一致 + `ocr_qf_last_error()` 取描述；翻译失败仍返回识别 JSON（6）。 |

### 坏处 / 局限

| 局限 | 说明 |
|---|---|
| **异常可能影响宿主** | DLL 在宿主进程内执行；虽然引擎调用已有互斥保护、翻译器逐次 start/stop，但极端异常（如子进程崩溃传播）可能波及宿主——不如 CLI/HTTP 的进程隔离。 |
| **CRT 运行时依赖** | 动态链接 CRT（/MD），部署需 `vcruntime140.dll` + `msvcp140.dll`（MSVC 14.51 运行时）与宿主同目录或在 PATH；宿主 CRT 版本过旧会加载失败。 |
| **引擎互斥串行** | 与 HTTP 服务相同：OCR 识别互斥串行，多线程并发 OCR 排队。 |
| **宿主需管理 DLL 加载** | 需 `LoadLibrary`/`GetProcAddress`（动态）或链接期链接（静态导入库）；宿主退出前建议 `ocr_qf_shutdown()` 释放引擎子进程。 |
| **配置不热更新** | `ocr_qf_init` 读取一次 `config.ini`；修改后需 `shutdown` + `init` 重载（或传自定义 `config_path` 重新 init）。 |
| **部署体积** | `build/` 需同时维护四个产物 + 运行时依赖（`runtime/python/`、`engines/`、`assets/models/`、`engines/onnx/` + `onnxruntime.dll`、`config.ini`），DLL 场景要求它们与 DLL 同目录。 |
| **无多实例隔离** | 同一宿主内多个模块共享一个引擎实例（单例语义），无法为不同配置建独立引擎；多配置场景应使用 HTTP（多端口）或多进程。 |
| **跨进程不可用** | DLL 只在宿主进程内生效；跨进程调用需回退到 HTTP 服务。 |

> CLI / HTTP / DLL 三者互补：脚本/CI 用 CLI，跨机器/浏览器用 HTTP，宿主应用内嵌用 DLL。

---

## 4. 构建

```bash
cd build
ninja ocr_qf_api ocr_qf_dll_test
# 产物：build/ocr_qf_api.dll、build/ocr_qf_dll_test.exe
```

- CMake 目标：`add_library(ocr_qf_api SHARED ...)`，链接 `winhttp`；与 CLI/HTTP 同样只含 `core + engines`。
- 构建环境：MSVC 14.51.36231 + Ninja + cl.exe（与任务1/2 一致）。
- 部署：`ocr_qf_api.dll` + `vcruntime140.dll` + `msvcp140.dll`（MSVC 运行时）与 `runtime/`、`engines/`（含 `engines/onnx/` + `onnxruntime.dll`）、`assets/`、`config.ini` 同目录。

---

## 5. 使用示例

### C++ 宿主（动态加载）

```cpp
HMODULE dll = LoadLibraryA("ocr_qf_api.dll");
int (*init)(const char*) = (int (*)(const char*))GetProcAddress(dll, "ocr_qf_init");
int (*ocrFile)(const char*, int, const char*, char*, size_t, size_t*) =
    (int (*)(const char*, int, const char*, char*, size_t, size_t*))GetProcAddress(dll, "ocr_qf_ocr_file");

init(nullptr);
char out[65536]; size_t len = 0;
int rc = ocrFile("shot.png", 1, "en", out, sizeof(out), &len);
if (rc == 0) {
    // out 是 UTF-8 JSON，解析 original_text / translated_text
}
ocr_qf_shutdown();
FreeLibrary(dll);
```

### Python（ctypes）

```python
import ctypes, json

dll = ctypes.WinDLL("ocr_qf_api.dll")
dll.ocr_qf_init.argtypes = [ctypes.c_char_p]
dll.ocr_qf_init.restype = ctypes.c_int
dll.ocr_qf_ocr_file.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                                ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
dll.ocr_qf_ocr_file.restype = ctypes.c_int

buf = ctypes.create_string_buffer(65536)
ln = ctypes.c_size_t(0)
dll.ocr_qf_init(None)

rc = dll.ocr_qf_ocr_file(b"shot.png", 1, b"en", buf, len(buf), ln)
if rc == 0:
    data = json.loads(buf.raw[:ln.value])
    print(data["original_text"], data["translated_text"])
elif rc == 6:
    print("识别成功，翻译失败:", dll.ocr_qf_last_error().decode())

dll.ocr_qf_shutdown()
```

### C#（P/Invoke）

```csharp
class OcrQf {
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern int ocr_qf_init(string configPath);
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern int ocr_qf_ocr_file(string path, int doTranslate,
        string targetLang, byte[] outBuf, int outSize, out int outLen);
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern void ocr_qf_shutdown();
}
```

---

## 6. 配置要点

- **默认配置**：`ocr_qf_init(nullptr)` 读 **DLL 目录**的 `config.ini`；可传任意路径重载。
- **路径解析**：相对路径（引擎/模型/Python）按 DLL 目录解析——DLL 必须与 `runtime/python/`、`engines/`、`assets/models/` 同目录（与 CLI/HTTP 的 exe 目录约定一致）。
- **Python 回退**：`runtime/python/Scripts/python.exe` 优先，缺失时回退 `E:/Functional/ppocr_venv/Scripts/python.exe`。
- **生命周期**：`init` → 任意次 OCR/翻译 → `shutdown`；`shutdown` 后调用返回 2，可重新 `init`。
- **并发模型**：`g_mutex` 保护引擎与 `g_cfg`；每次调用取配置本地副本（数据竞争防护，与 HTTP 服务同一模式）。
- **缓冲建议**：识别结果 JSON 可能较大（多文本块），建议 out 缓冲区 ≥ 64 KB；`*out_len` 返回实际长度，超长时截断。

---

## 7. 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `LoadLibrary` + 7 个 `GetProcAddress` | 全部非空 | ✅ |
| 未 init 调用 OCR / 翻译 | 返回 2 + `last_error` 非空 | ✅ |
| `ocr_qf_version` | 0，含 `ocr_qf_dll` | ✅ |
| 空数据 / 空缓冲区 / 空文本 | 返回 2 | ✅ |
| 不存在的文件 | 返回 7 + 错误含文件名 | ✅ |
| 真实 PNG OCR（paddle） | 0，3 块，置信度 0.898，文本准确 | ✅ |
| 第二次 OCR（引擎热缓存） | 0，0.06s（首次 0.81s 含启动） | ✅ |
| `ocr_qf_ocr_image`（原始字节） | 0 | ✅ |
| 带翻译（沙箱无外网） | 返回 6，识别 JSON 完整（含 `original_text`） | ✅ |
| `ocr_qf_translate`（无外网） | 6 + `last_error`（MyMemory 状态异常） | ✅ |
| `shutdown` 后调用 | 返回 2；可重新 `init` → 0 | ✅ |
| Python `ctypes` 全流程 | init / ocr / translate / shutdown 正常 | ✅ |
| 损坏 BMP（头声明 2880054 字节 ≠ 实际 2880046） | 返回 5（PaddleOCR 301），宿主不崩溃 | ✅ |
| 验证宿主 `ocr_qf_dll_test.exe` | 23/23 PASS | ✅ |
