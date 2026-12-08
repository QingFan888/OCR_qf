# OCR_qf API 参考

> 本文档是 OCR_qf 对外**接口契约**的唯一权威来源，覆盖三个外壳：
> **HTTP RESTful 服务**、**DLL 纯 C ABI**、**CLI 命令行**。
> 面向：需要接入 OCR_qf 的调用方（前端、宿主程序、脚本），以及维护接口兼容性的开发者。
>
> 相关文档：[`ARCHITECTURE.md`](ARCHITECTURE.md)（分层架构）、[`USAGE_GUIDE.md`](USAGE_GUIDE.md)（使用指南）、[`TESTING.md`](TESTING.md)（测试）。
>
> **版本**：本文档对应 `kAppVersion = v1.0.4`（定义于 `config/app_config.hpp`，GUI / CLI / HTTP / DLL 四端同源）。

---

## 0. 三个外壳的共同契约

四个外壳（GUI / CLI / HTTP / DLL）共享同一套核心逻辑，**JSON 字段契约完全一致**——
序列化只有一处实现：`core/session.cpp` 的 `toJson()` / `toTranslateJson()` / `blocksToJson()`。

因此本文档第 4 节的「响应 JSON 字段表」对 **CLI stdout、HTTP 响应体、DLL 输出缓冲区** 三处同时生效。
修改字段前请同时核对这三处消费者。

| 外壳 | 可执行文件 / 库 | 输入 | 输出 | 引擎生命周期 |
|---|---|---|---|---|
| GUI | `OCR_qf.exe` | 界面交互 | 界面 + 剪贴板 | 常驻 |
| CLI | `ocr_qf_cli.exe` | 参数 + 文件/剪贴板 | stdout 单行 JSON | 一次性（每次重启引擎） |
| HTTP | `ocr_qf_http.exe` | HTTP 请求 | HTTP JSON 响应 | 常驻（引擎懒加载复用） |
| DLL | `ocr_qf_api.dll` | C 函数调用 | JSON 写入调用方缓冲区 | 常驻（`ocr_qf_init` 后） |

---

## 1. HTTP RESTful API（`ocr_qf_http.exe`）

### 1.1 启动与命令行参数

```
ocr_qf_http.exe --port <port> [--bind <ip>] [--token <t> | --token-file <p>] [--config <path>]
ocr_qf_http.exe --help
```

| 参数 | 默认值来源 | 说明 |
|---|---|---|
| `--port <n>` | `config.ini` 的 `external.http.port`，再缺省 **8080** | 监听端口。命令行显式传入时优先级最高；范围 `1..65535`，越界退出码 2 |
| `--bind <ip>` | `config.ini` 的 `external.http.bind`，再缺省 **127.0.0.1** | 监听地址。仅支持 IPv4（`inet_pton(AF_INET, ...)`），**填 `::1` 会报「无效地址」并退出 2** |
| `--token <t>` | `config.ini` 的 `external.http.token` | 访问令牌。**会出现在进程命令行里**，仅临时调试用（见下方 S3 说明） |
| `--token-file <p>` | — | 从文件读令牌，内容去首尾空白。**推荐**：令牌不出现在进程命令行中。文件读取失败退出码 2 |
| `--config <path>` | exe 目录下的 `config.ini` | 配置文件路径。相对路径按 **exe 目录**解析，非当前工作目录 |
| `--help` / `-h` | — | 打印帮助后退出 0 |

**令牌传参优先级**（高 → 低，S3，2026-12-08）：

| 序 | 来源 | 是否暴露于进程命令行 |
|---|---|---|
| 1 | `--token-file <p>` | 否 |
| 2 | 环境变量 `OCR_QF_HTTP_TOKEN` | 否 |
| 3 | `--token <t>` | **是** |
| 4 | `config.ini` 的 `external.http.token` | 否 |

> **为什么要加 `--token-file` 与环境变量（S3）**：Windows 下 Process Explorer /
> `GetProcessImageFileName` 等工具都能看到进程的完整命令行，`--token <t>` 等于把令牌
> 暴露给同机任何能列进程的用户。前两种途径不会把令牌写进命令行。
> 注意环境变量并非绝对安全——同机进程仍可 `OpenProcess` 读环境块——但门槛高于命令行，
> 且不会出现在进程列表工具的显眼位置。
>
> 启动日志会打印**令牌来源**（不打印令牌本身），便于确认实际生效的是哪一路。

**启动期硬性校验**（任一不满足即拒绝启动，退出码 2）：

1. **非回环绑定必须配令牌**。`bind` 不属于 `127.0.0.1` / `localhost` / `::1` 时（即 `0.0.0.0` 或局域网 IP），令牌为空则拒绝启动。
   理由：服务无用户体系，绑到 `0.0.0.0` 又无令牌时，局域网内任何设备都能调用 `/ocr` 与 `/translate`，后者还会携带 `translate.online_api_key` 消耗本机的 API 额度。
2. **令牌长度不得少于 8 位**（四种来源任一）。短令牌视为弱口令，形同虚设。

> 注意 `isLoopbackBind()` 的判定包含 `::1`，但 `--bind` 的实际解析走 `inet_pton(AF_INET, ...)`，
> 因此 `::1` 能通过「回环」检查却过不了地址解析——**IPv6 绑定当前不可用**。

### 1.2 认证

除 `GET /health` 与 `OPTIONS` 预检外，所有请求都须携带令牌，二者任选其一：

```
# 方式一：请求头（推荐）
X-OCR-QF-Token: <token>

# 方式二：查询参数
POST /ocr?token=<token>
```

- 请求头优先于查询参数。
- 比较采用**定长逐字节 XOR**，避免 `std::string ==` 的提前返回造成的时序侧信道。
- 查询串**不做 URL 解码**——令牌由命令行/文件/环境变量/配置提供，不含需转义的字符；若令牌含 `&`、`=`、空格等字符，请改用请求头。
- 令牌错误或缺失 → `401`，响应体 `{"ok":false,"error":"缺少或无效的访问令牌","error_code":401}`。

### 1.3 路由表

| 方法 | 路径 | 需要令牌 | 说明 |
|---|---|---|---|
| `GET` | `/health` | 否 | 健康检查 + 当前引擎/后端状态 |
| `POST` | `/ocr` | 是 | 图片 OCR（base64），默认不翻译 |
| `POST` | `/translate` | 是 | 纯文本翻译 |
| `POST` | `/ocr_translate` | 是 | 图片 OCR + 翻译（组合） |
| `OPTIONS` | 任意 | 否 | CORS 预检 |
| 其他 | 任意 | — | `404`，`{"ok":false,"error":"未知路由 <METHOD> <path>","error_code":404}` |

**方法与路径必须同时匹配**：`GET /ocr` 会落到 404 分支（而非 405），因为路由判定是 `method == "POST" && path == "/ocr"` 的合取。

### 1.4 `GET /health`

```bash
curl http://127.0.0.1:8080/health
```

```json
{"ok":true,"status":"ok","engine":"onnx","translate_backend":"mymemory","translate_enabled":false}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 恒为 `true`（服务能响应即健康） |
| `status` | string | 恒为 `"ok"` |
| `engine` | string | 当前 OCR 引擎名，取自 `kEngineNames` |
| `translate_backend` | string | 当前翻译后端名，取自 `kBackendNames` |
| `translate_enabled` | bool | `config.ini` 的 `enable_translate` |

### 1.5 请求体字段（JSON）

所有 POST 路由的请求体都是 JSON 对象，**所有字段值均按字符串读取**（`jsonField` 返回 `std::string`）。
布尔与数字请传字符串形式：`"translate":"true"`、`"port":"8080"`。

| 字段 | 适用路由 | 类型（线上传输） | 说明 |
|---|---|---|---|
| `image_base64` | `/ocr`、`/ocr_translate` | string | base64 编码的 PNG/BMP。**必需**，缺失或解码为空 → 400 |
| `text` | `/translate` | string | 待翻译文本。**必需**，缺失 → 400 |
| `engine` | `/ocr`、`/ocr_translate` | string | `tiny` \| `paddle` \| `ai` \| `onnx`。非法值 → 400 |
| `backend` | **仅** `/translate` | string | `mymemory` \| `onlineapi` \| `localhttp` \| `llamacpp`。非法值 → 400 |
| `source_lang` | 全部 | string | 源语言（如 `auto` / `en` / `zh-CN`）。空则用配置值 |
| `target_lang` | 全部 | string | 目标语言。空则用配置值 |
| `translate` | `/ocr`、`/ocr_translate` | string | `"true"` 时附带翻译。`/ocr` 默认 `false`，`/ocr_translate` 默认 `true` |

**请求级隔离**：`engine` / `backend` / 语种只作用于**当前请求**，通过参数传入会话，
不写入全局基线配置——并发请求互不串扰（2026-12-08 P0-ARCH1 修复）。

> **`/ocr_translate` 不接受 `backend` 字段**。`doOcr()` 只读取 `image_base64` / `engine` /
> `translate` / `source_lang` / `target_lang`，翻译后端始终取 `config.ini` 的
> `translate.backend`。若需要在组合路由里指定后端，目前只能改配置后重启服务。
> （`/translate` 路由则完整支持 `backend` 覆盖。）

**请求体解析是严格的**：使用 `core/json_parse.hpp` 的递归下降解析器，只认「处于对象键位置」的键。
这意味着：
- 字段名互为子串不会误命中（`my_image_base64` 里的 `image_base64` 不会被当作 `image_base64`）；
- 字符串值内部的同名文本不会被当作键；
- **字面量/数字做语法校验（C3，2026-12-08）**：`true`/`false`/`null` 精确匹配，数字按
  RFC 8259 number 语法校验（拒绝前导零 `01`、尾随小数点 `1.`、`NaN`、`Inf`、裸标识符
  `abc`、负号后无数字等）——语法非法整体判 `400`。数值大小/范围不在本层防护
  （如 `{"port":99999999999999999999}` 语法合法但会溢出业务 `atoi`），由消费点处理；
- 语法非法的 JSON → `400`，响应体 `{"ok":false,"error":"请求体不是合法 JSON: <原因>","error_code":400}`。

**`image_base64` 的非法字符阈值（S2，2026-12-08）**：`base64Decode` 对非法字符（`=` 填充、
换行等）一律跳过，但会先统计非法字符占比——**超过 50% 即判为构造输入，直接返回空**，
上层回 `400`「image_base64 解码失败或为空」，不再白烧一遍解码 CPU。

阈值取 50% 是刻意的宽松值：合法 base64 在 MIME 传输中会带换行（每 76 字符一个 `\r\n`）、
尾部有 `=` 填充，这些都被判为非法字符，阈值太紧会误杀合法输入。判定用整数式
`(n - valid) * 2 > n`，避免浮点比较。少量分隔符掺入合法 base64 仍正常解码。

### 1.6 请求示例

```bash
# OCR（base64 图片）
curl -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d '{"image_base64":"iVBORw0KGgo...","engine":"onnx"}'

# OCR + 翻译，指定后端与语种
curl -X POST http://127.0.0.1:8080/ocr_translate \
  -H "Content-Type: application/json" \
  -d '{"image_base64":"iVBORw0KGgo...","target_lang":"zh-CN","backend":"onlineapi"}'

# 纯文本翻译
curl -X POST http://127.0.0.1:8080/translate \
  -H "Content-Type: application/json" \
  -d '{"text":"hello world","source_lang":"en","target_lang":"zh-CN"}'

# 带令牌（非回环绑定场景）
curl -X POST http://192.168.1.50:8080/ocr \
  -H "Content-Type: application/json" \
  -H "X-OCR-QF-Token: your-secret-token" \
  -d '{"image_base64":"iVBORw0KGgo..."}'
```

### 1.7 响应

**成功**（`/ocr`、`/ocr_translate`）——完整字段见[第 4 节](#4-响应-json-字段契约)。

**成功**（`/translate`）——由 `toTranslateJson()` 生成，字段集与 OCR 响应不同：

```json
{
  "ok": true,
  "backend": "onlineapi",
  "original_text": "hello world",
  "translated_text": "你好，世界",
  "source_lang": "en",
  "target_lang": "zh-CN",
  "translate_ms": 312.5
}
```

**失败**——统一由 `jsonError(msg, code)` 构造，只有三个字段：

```json
{"ok":false,"error":"缺少 image_base64","error_code":400}
```

### 1.8 状态码与错误语义

| HTTP 状态 | 触发条件 | `error_code` |
|---|---|---|
| `200 OK` | 正常响应 | — |
| `400 Bad Request` | 请求行无法解析；JSON 语法非法；缺少必需字段；未知 `engine` / `backend`；`Content-Length` 非法或请求体未收全 | 400 |
| `401 Unauthorized` | 缺少或无效令牌（非回环绑定时） | 401 |
| `404 Not Found` | 方法与路径组合未命中任何路由 | 404 |
| `413 Payload Too Large` | 请求体超过 **16 MB** 上限 | 413 |
| `500 Internal Server Error` | 引擎/翻译抛出异常；OCR 失败 | 500 |
| `502 Bad Gateway` | `/translate` 的上游翻译服务失败 | 502 |
| `503 Service Unavailable` | 并发连接数超过上限 | 503 |

**关于 500 的两个注意点**：

1. OCR 失败统一映射为 500。`doOcr()` 里的 `int code = (r.error_code == 5) ? 500 : 500;` 两个分支同值——
   引擎内部错误码（4/5）不向 HTTP 客户端透传，只体现在 `error` 文本里。
2. 任何从引擎子进程或翻译器抛出的异常都被连接线程捕获并转成 500，**服务进程不会因此退出**。

**关于 502 与 `/ocr_translate` 的差异**：`/translate` 翻译失败会返回 502 错误响应；
但 `/ocr_translate` 翻译失败时**不改变 HTTP 状态码**（仍 200），识别结果照常返回，
失败信息体现在响应体的 `translation_ok:false` 与 `translation_error` 字段里。

### 1.9 请求体上限与 `Content-Length` 处理

上限常量：`hu::kMaxBodyBytes = 16 * 1024 * 1024`（16 MB）。
依据：一张 4K 截图 PNG 约 2~8 MB，base64 后约 ×1.37，16 MB 已覆盖极端场景。

超限的两种触发路径：
- **声明了超大 `Content-Length`** → `contentLength()` 返回 `-2`，不读 body，直接 413；
- **实际字节数超过上限** → `recvAll()` 累计校验失败，关闭连接（此时客户端可能收不到响应体）。

`Content-Length` 解析为**三态**（`hu::contentLength()`）：

| 返回值 | 含义 | 处理 |
|---|---|---|
| `>= 0` | 合法长度（0 表示无请求体） | 按声明长度读满 body |
| `-1` | 头缺失 | 按「无 body」处理，请求头即全部数据 |
| `-2` | 声明了但非法（非数字 / 负数 / 超上限） | 不继续读 body，交路由判定 400 / 413 |

旧实现用 `atol` 且不校验范围，负值与超大值会原样进入长度计算，
`len + hdrEnd + 4` 为负时转 `size_t` 会变成巨大值（未定义行为）。现已修复。

**收包纪律**：只有「按声明长度收满」才算成功。`recv` 返回 `<= 0`（超时 / 对端关闭 / 错误）时明确失败并关闭连接，
不会把半截 body 当完整请求继续解析。接收超时 **30 秒**。

### 1.10 并发模型

- **上限 16 个并发连接**（`kMaxConcurrentConns`），超出**立即回 503 并关闭，不排队**（排队会放大占用）。
- 每个连接一个 `std::thread`，用 RAII guard 在连接线程结束（含异常路径）时归还计数。
- 引擎与翻译器由常驻 `OcrSession` 内部互斥锁串行化保护，多线程调用安全。
- 每个响应发完即 `Connection: close` 关闭连接（**不支持 HTTP keep-alive**，也不支持流水线）。

### 1.11 CORS

所有响应（含错误响应）都带以下头：

```
Access-Control-Allow-Origin: *
Access-Control-Allow-Methods: GET, POST, OPTIONS
Access-Control-Allow-Headers: Content-Type, X-OCR-QF-Token
Access-Control-Max-Age: 86400
```

`Allow-Origin` 用 `*` 是安全的：认证走自定义头 `X-OCR-QF-Token` 或 `?token=` 查询参数，
**不使用 Cookie / HTTP 认证**，因此不存在凭据随跨域请求自动携带的问题。
（浏览器仅在「带凭据请求」`withCredentials` 模式下禁用 `*`，本服务不适用该模式。）

`OPTIONS` 预检**不需要令牌**（预检不带业务数据），响应体为 `{"ok":true}`。

---

## 2. DLL API（`ocr_qf_api.dll`）

### 2.1 设计约束

- **纯 C ABI**（`extern "C"`），无 C++ 名字修饰，C / C++ / C# / Python `ctypes` 均可直接链接或动态加载。
- 头文件：`dll/ocr_qf_api.hpp`。
- **引擎常驻**：`ocr_qf_init` 后引擎懒加载并常驻。首次 OCR 调用约 2–10 s（模型加载），之后复用。
- **线程安全**：内部互斥锁（`g_mutex`）保护引擎与配置，多线程调用安全——但会**完全串行化**，不会并行加速。
  注意 `ocr_qf_init` / `ocr_qf_shutdown` 也走同一把锁，**不要在其它线程调用 OCR 的同时调 shutdown**。
- **路径解析**：相对路径按 **DLL 所在目录**解析，因此 DLL 必须与 `runtime/`、`engines/`、`assets/` 同目录部署。
- 结果以 **JSON 字符串**返回（与 CLI / HTTP 字段一致），调用方自行解析。

### 2.2 错误码

```c
#define OQR_OK              0   /* 成功 */
#define OQR_ERR_PARAM       2   /* 参数错误：空指针、缓冲区过小、未初始化 */
#define OQR_ERR_ENGINE      4   /* OCR 引擎启动失败 */
#define OQR_ERR_OCR         5   /* OCR 识别失败 */
#define OQR_ERR_TRANSLATE   6   /* 翻译失败（识别结果仍在 out 缓冲区中） */
#define OQR_ERR_INPUT       7   /* 输入读取失败（文件不存在等） */
```

与 CLI 退出码体系一致。**注意 `OQR_ERR_TRANSLATE`（6）是「部分成功」**：
识别 JSON 已经写入 `out`，调用方仍可读取 `original_text` 与 `blocks`。

### 2.3 生命周期

```c
int ocr_qf_init(const char* config_path);
void ocr_qf_shutdown(void);
```

- `config_path` 为 `NULL` 或空串时读 **DLL 所在目录**的 `config.ini`（与 CLI 的 exe 目录约定一致）。
- 配置文件缺失时回落到内置默认路径，**仍返回 `OQR_OK`**（不视为错误）。
- **`external.dll.enabled` 开关**：若 `config.ini` 中该键为 `0`，`ocr_qf_init` 会拒绝初始化并返回
  `OQR_ERR_PARAM`，`ocr_qf_last_error()` 为 `"DLL 外部入口已在设置中关闭"`。
  该开关默认 `1`（开启），由 GUI 的「外部入口」页维护。
- `ocr_qf_shutdown()` 释放引擎与全部资源，调用后须重新 `init` 才能再用。**可重复调用**（未初始化时为空操作）。
- 未调用 `init` 就调用任何 OCR / 翻译函数 → 返回 `OQR_ERR_PARAM`，`ocr_qf_last_error()` 为 `"未调用 ocr_qf_init"`。

### 2.4 OCR

```c
int ocr_qf_ocr_image(const unsigned char* data, size_t data_len,
                     int do_translate, const char* target_lang,
                     char* out, size_t out_size, size_t* out_len);

int ocr_qf_ocr_file(const char* path,
                    int do_translate, const char* target_lang,
                    char* out, size_t out_size, size_t* out_len);
```

| 参数 | 说明 |
|---|---|
| `data` / `data_len` | 图片字节（PNG/BMP）。为空或 `data_len == 0` → `OQR_ERR_PARAM` |
| `path` | 图片文件路径。相对路径按 DLL 目录解析。读取失败 → `OQR_ERR_INPUT` |
| `do_translate` | 非 0 时附带翻译 |
| `target_lang` | `NULL` 或 `""` 时用配置默认目标语言 |
| `out` / `out_size` | 输出缓冲区。**为空或 `out_size == 0` → `OQR_ERR_PARAM`** |
| `out_len` | 输出实际长度（见下方缓冲区语义） |

**返回值**：`0` 成功；`4` 引擎启动失败；`5` OCR 失败；`6` 翻译失败（识别 JSON 仍写入）；`7` 数据为空；`2` 未初始化 / 参数错误。

**缓冲区语义（重要）**：`*out_len` 返回 JSON 的**实际长度**，可能**大于** `out_size`。
此时 `out` 被**截断**写入（只写了 `out_size` 字节），内容不是合法 JSON。

```c
char buf[65536];
size_t len = 0;
int rc = ocr_qf_ocr_file("shot.png", 0, "zh-CN", buf, sizeof(buf), &len);
if (rc == OQR_OK && len <= sizeof(buf)) {
    buf[len] = '\0';              /* out_len 不含结尾 NUL，需自行补 */
    /* 解析 buf */
} else if (len > sizeof(buf)) {
    /* 缓冲区不足：按 len 重新分配后重试 */
}
```

> `writeOut()` 不写结尾 NUL。`out_len` 是「JSON 字节数」，不是「含 NUL 的长度」。

### 2.5 翻译

```c
int ocr_qf_translate(const char* text, const char* src_lang,
                     const char* tgt_lang,
                     char* out, size_t out_size, size_t* out_len);
```

纯文本翻译，输出 `toTranslateJson()` 格式（字段见[第 4.3 节](#43-翻译结果-tojson)）。

- `src_lang` / `tgt_lang` 为 `NULL` 或 `""` 时用配置默认。
- `text` 为空 → `OQR_ERR_PARAM`。
- 成功返回 `0`；`OQR_ERR_TRANSLATE`（6）表示上游翻译服务失败，详情见 `ocr_qf_last_error()`。

### 2.6 杂项

```c
int ocr_qf_version(char* out, size_t out_size);
const char* ocr_qf_last_error(void);
```

- `ocr_qf_version()` 输出版本 JSON：`{"tool":"ocr_qf_dll","version":"v1.0.4"}`。
  版本号来自 `kAppVersion`，与 GUI / CLI 同源。
  **该函数不要求先 `ocr_qf_init`**，也不校验 `out` 是否为空（传 `NULL` 时只写 `out_len`，不写内容），
  因此可在初始化失败时用它探测 DLL 版本。
- `ocr_qf_last_error()` 返回 UTF-8 错误描述。内部是 **`thread_local` 快照缓冲区**：
  每次调用把当前错误拷贝到本线程的静态串再返回其指针，因此**不同线程各自独立**，
  但同一线程内**下次调用会覆盖**，需自行拷贝。

### 2.7 典型调用序列

```c
#include "dll/ocr_qf_api.hpp"

ocr_qf_init(NULL);                    /* NULL = 读 DLL 目录 config.ini */

char buf[65536];
size_t len = 0;

ocr_qf_ocr_file("shot.png", 0, NULL, buf, sizeof(buf), &len);
ocr_qf_translate("你好", "auto", "en", buf, sizeof(buf), &len);

ocr_qf_shutdown();
```

Python `ctypes` 加载示例：

```python
import ctypes
dll = ctypes.CDLL("./ocr_qf_api.dll")

dll.ocr_qf_init.argtypes = [ctypes.c_char_p]
dll.ocr_qf_init.restype = ctypes.c_int
dll.ocr_qf_ocr_file.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                                ctypes.c_char_p, ctypes.c_size_t,
                                ctypes.POINTER(ctypes.c_size_t)]
dll.ocr_qf_ocr_file.restype = ctypes.c_int

assert dll.ocr_qf_init(None) == 0
buf = ctypes.create_string_buffer(65536)
out_len = ctypes.c_size_t(0)
rc = dll.ocr_qf_ocr_file(b"shot.png", 0, None, buf, 65536, ctypes.byref(out_len))
if rc == 0 and out_len.value <= 65536:
    print(buf.value.decode("utf-8"))
dll.ocr_qf_shutdown()
```

---

## 3. CLI（`ocr_qf_cli.exe`）

### 3.1 用法

```
ocr_qf_cli.exe [输入] [选项]
```

**输入四选一，必须提供恰好一个**（0 个或多个都退出码 2）：

| 参数 | 说明 |
|---|---|
| `--image <file>` | PNG/BMP 图片文件 → 走 OCR |
| `--clipboard-image` | 系统剪贴板中的图片（`CF_DIB`）→ 走 OCR |
| `--text <string>` | 直接传入待翻译文本 → 跳过 OCR |
| `--clipboard-text` | 系统剪贴板中的文字（`CF_UNICODETEXT`）→ 跳过 OCR |

### 3.2 选项

| 参数 | 说明 |
|---|---|
| `--engine <tiny\|paddle\|ai\|onnx>` | OCR 引擎。默认读 `config.ini` |
| `--backend <mymemory\|onlineapi\|localhttp\|llamacpp>` | 翻译后端。默认读 `config.ini` |
| `--source-lang <code>` | 源语言（`auto` / `en` / `zh-CN` …） |
| `--target-lang <code>` | 目标语言 |
| `--no-translate` | 只做识别 / 原文，跳过翻译（等价于把 `enable_translate` 置 false） |
| `--config <path>` | 配置文件。默认 exe 目录 `config.ini` |
| `--help` / `-h` | 显示帮助，退出 0 |
| `--version` / `-v` | 输出版本 JSON，退出 0 |

**命令行覆盖只影响本次进程**，不回写 `config.ini`。

### 3.3 退出码

| 码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 未分类错误（异常） |
| `2` | 参数 / 用法错误（缺参数、未知参数、输入来源冲突、端口越界等） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败（识别 / 原文成功，仍输出结果） |
| `7` | 输入读取失败（文件不存在 / 剪贴板为空） |

### 3.4 输出

stdout 输出**单行 JSON**（`toJson()` 格式）。`--version` 输出：

```json
{"tool":"ocr_qf_cli","version":"v1.0.4"}
```

`input` 字段的取值随输入来源变化：

| 来源 | `input` 值 |
|---|---|
| `--image shot.png` | `image:shot.png` |
| `--clipboard-image` | `clipboard-image` |
| `--text` / `--clipboard-text` | `text` |

### 3.5 示例

```bash
ocr_qf_cli.exe --image shot.png --engine onnx
ocr_qf_cli.exe --clipboard-image --target-lang en
ocr_qf_cli.exe --text "hello world" --backend mymemory --target-lang zh-CN
ocr_qf_cli.exe --image shot.png --no-translate
```

---

## 4. 响应 JSON 字段契约

由 `core/session.cpp` 的 `toJson()` 统一生成，**CLI / HTTP / DLL 三处完全一致**。
字段顺序固定（调用方不应依赖顺序解析，但顺序变更会影响按文本比对的测试）。

### 4.1 成功响应（`toJson`，`ok == true`）

```json
{
  "ok": true,
  "input": "image:shot.png",
  "engine": "onnx",
  "translate_backend": "mymemory",
  "original_text": "识别出的文本",
  "blocks": [
    {"text": "识别出的文本", "confidence": 0.9876, "box": [12, 34, 56, 78]}
  ],
  "has_confidence": true,
  "confidence": 0.9876,
  "translated_text": "",
  "translation_ok": false,
  "translation_error": "",
  "engine_start_ms": 1523.4,
  "ocr_ms": 88.2,
  "translate_ms": 0.0,
  "total_ms": 1611.6,
  "timestamp": "2026-12-08T20:11:33"
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 识别是否成功 |
| `input` | string | 输入来源描述（见 3.4） |
| `engine` | string | 实际使用的 OCR 引擎名 |
| `translate_backend` | string | 实际使用的翻译后端名 |
| `original_text` | string | OCR 识别出的全文 |
| `blocks` | array | 分块结果，见 4.2 |
| `has_confidence` | bool | 置信度是否可用（见下方说明） |
| `confidence` | number | 各块置信度的**算术平均**，`%.4f` 格式 |
| `translated_text` | string | 译文。未翻译时为空串 |
| `translation_ok` | bool | 翻译是否成功 |
| `translation_error` | string | 翻译失败原因。成功时为空串 |
| `engine_start_ms` | number | 引擎启动耗时（ms，double） |
| `ocr_ms` | number | OCR 识别耗时（ms，double） |
| `translate_ms` | number | 翻译耗时（ms，double）。未翻译为 0 |
| `total_ms` | number | 总耗时（ms）。**含翻译耗时**（P1-1） |
| `timestamp` | string | 本地时间，格式 `YYYY-MM-DDTHH:MM:SS`（**不含时区**） |

**`has_confidence` 的语义（P1-4）**：以下两种情况会置为 `false`：

1. `blocks` 为空（没有识别到任何块）；
2. 所有块的置信度之和 `<= 0`（引擎不提供置信度，例如 AI vision 接口）。

这样设计的目的是避免「0 置信度」被误读为「极低置信度」而触发警示，
也避免输出 `has_confidence:true` + `confidence:0` 的矛盾语义。
**调用方应先看 `has_confidence`，再决定是否采信 `confidence` 数值。**

### 4.2 `blocks[]` 元素

```json
{"text": "文本", "confidence": 0.9876, "box": [x, y, w, h]}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `text` | string | 该块的识别文本（已转义） |
| `confidence` | number | 该块置信度，`%.4f` 格式 |
| `box` | array | 外接矩形 `[x, y, w, h]`，整数像素坐标 |

> `box` 的语义是 **x, y, w, h**（左上角 + 宽高），不是 `[x1,y1,x2,y2]`。
> 多点多边形块会先取**外接矩形**再输出（2026-12-08 M1 修复：旧实现只命中第一个点，
> 导致 bbox 退化为单点）。

### 4.3 翻译结果（`toTranslateJson`）

`/translate` 路由与 DLL 的 `ocr_qf_translate()` 使用此格式，**字段集与 4.1 不同**：

```json
{
  "ok": true,
  "backend": "onlineapi",
  "original_text": "hello",
  "translated_text": "你好",
  "source_lang": "en",
  "target_lang": "zh-CN",
  "translate_ms": 312.5
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 翻译是否成功 |
| `backend` | string | 翻译后端名 |
| `original_text` | string | 原文 |
| `translated_text` | string | 译文 |
| `source_lang` | string | 实际使用的源语言 |
| `target_lang` | string | 实际使用的目标语言 |
| `translate_ms` | number | 翻译耗时（ms） |

注意此处键名是 **`backend`**，而 4.1 中是 **`translate_backend`**。

### 4.4 失败响应

**HTTP 层错误**（`jsonError()`）——只有三个字段：

```json
{"ok":false,"error":"缺少 image_base64","error_code":400}
```

**引擎层失败**（`toJson()` 的 `!ok` 路径）——四个字段：

```json
{"ok":false,"input":"image","error":"OCR 引擎启动失败 (onnx)","error_code":4}
```

| `error_code` | 来源 |
|---|---|
| `400` / `401` / `404` / `413` / `500` / `502` / `503` | HTTP 层（与状态码同值） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败 |
| `7` | 输入读取失败 |

> HTTP 路由对引擎错误码做了收敛：`doOcr()` 里引擎失败一律映射为 HTTP 500，
> 但响应体的 `error_code` 也写成 500（不透传内部的 4/5）。
> DLL 侧则**保留**原始错误码（4/5/6/7），见 2.2。

---

## 5. 外部入口开关（`config.ini`）

GUI 的「外部入口」页维护三个开关，对应 `config.ini` 的三个键。
三个开关**均已生效**，但生效层次不同——CLI / HTTP 在 **launcher 转发层**拦截，
DLL 在 **初始化时**拦截：

| 配置键 | 字段 | 默认 | 实际消费点 | 生效方式 |
|---|---|---|---|---|
| `external.cli.enabled` | `external_cli` | `1` | `app/launcher.cpp:159`（`--cli` 分支） | **已生效**——为假时弹错误框并返回退出码 `2`，不转发给 `ocr_qf_cli.exe` |
| `external.http.enabled` | `external_http` | `1` | `app/launcher.cpp:166`（`--http` 分支） | **已生效**——为假时弹错误框并返回退出码 `2`，不转发给 `ocr_qf_http.exe` |
| `external.dll.enabled` | `external_dll` | `1` | `dll/ocr_qf_dll.cpp:120` 的 `ocr_qf_init()` | **已生效**——为 `0` 时拒绝初始化，返回 `OQR_ERR_PARAM` |

取值解析接受 `1` / `true` / `True` / `yes` 为真，其余为假（launcher 与 GUI 共用
`config/app_config.cpp` 的 `readIniBoolEarly`，缺省/键缺失一律视为开启以兼容旧配置）。

> **生效范围的前提**：CLI / HTTP 两个开关由 `OCR_qf.exe`（launcher）在转发前检查，
> 读取的是 **launcher 同目录的 `config.ini`**。
> 因此**直接调用 `ocr_qf_cli.exe` / `ocr_qf_http.exe` 会绕过该开关**——
> 这两个外壳进程自身不再检查开关，它们被设计为只经 launcher 启动。
> 若需要强制停用，应确保用户只通过 `OCR_qf.exe --cli` / `--http` 入口访问；
> 对 HTTP 而言，另可把 `external.http.bind` 指向不可达地址作为补充手段。

真正对 HTTP 服务起作用的是同节的这几个键：

| 配置键 | 默认 | 作用 |
|---|---|---|
| `external.http.port` | `8080` | 监听端口（`--port` 可覆盖）。**需为 1~65535 的纯数字**；非法值（非数字/越界/前导零）在 loadConfig 被钳制为 8080，HTTP 服务启动时若检测到非法配置会打印告警并回落（2026-12-08，C2） |
| `external.http.bind` | `127.0.0.1` | 监听地址（`--bind` 可覆盖）。**非回环值会触发令牌强制校验** |
| `external.http.token` | 空 | 访问令牌（优先级最低，见 1.1 的四级优先级链） |

---

## 6. 共享常量

### 6.1 引擎名（`core/session.hpp`）

```cpp
inline constexpr const char* kEngineNames[] = {"tiny", "paddle", "ai", "onnx"};
```

| 索引 | 名称 | 枚举 | 说明 |
|---|---|---|---|
| 0 | `tiny` | `EngineType::Tiny` | 内置 Python 运行时 + PaddleOCR-json |
| 1 | `paddle` | `EngineType::Paddle` | 独立 PaddleOCR-json 子进程 |
| 2 | `ai` | `EngineType::AI` | 视觉大模型（OpenAI 兼容 / 豆包 / Kimi / 智谱 / Ollama） |
| 3 | `onnx` | `EngineType::Onnx` | 原生 C++ ONNX Runtime（**推荐**，无 Python 依赖） |

### 6.2 翻译后端名（`core/session.hpp`）

```cpp
inline constexpr const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
```

| 索引 | 名称 | 枚举 | 说明 |
|---|---|---|---|
| 0 | `mymemory` | `TranslateBackend::MyMemory` | 免费公共接口，有配额限制 |
| 1 | `onlineapi` | `TranslateBackend::OnlineApi` | 需配置 `translate.online_api_key` |
| 2 | `localhttp` | `TranslateBackend::LocalHttp` | 本地 HTTP 翻译服务 |
| 3 | `llamacpp` | `TranslateBackend::LlamaCpp` | 本地 llama.cpp 推理 |

### 6.3 名称表与枚举的契约（重要）

**名字表项数必须等于对应枚举的项数**，且索引即枚举值。
CLI 与 HTTP 的校验循环都用 `sizeof` 推导上界：

```cpp
constexpr int kEngineCount = static_cast<int>(
    sizeof(ocr_qf::kEngineNames) / sizeof(ocr_qf::kEngineNames[0]));
for (int k = 0; k < kEngineCount; ++k) { /* ... */ }
```

> **历史教训（2026-12-08）**：HTTP 侧的引擎校验曾写死 `for (int k = 0; k < 3; ++k)`，
> 而 `kEngineNames` 有 4 项，导致 `"onnx"` 永远匹配不上、被误报为「未知引擎」400——
> 而 CLI 侧用的是 `k < 4`，两端行为不一致。
> 现已全部改为 `sizeof` 推导，并在 `app/session_json_test.cpp` 的用例 6 中
> 把「名字表项数 == 枚举项数」钉成断言，增删引擎 / 后端时测试会立刻失败。

---

## 7. 版本与兼容性

- 版本号单一来源：`config/app_config.hpp` 的 `kAppVersion`（当前 `v1.0.4`）。
  GUI 水印、CLI `--version`、DLL `ocr_qf_version()` 三处同源。
- **向后兼容策略**：响应 JSON **只增字段、不改已有字段语义、不删除字段**。
  调用方应按键名解析，不要依赖字段顺序或字段总数。
- `timestamp` 使用本地时间且**不含时区信息**，跨时区场景请自行换算。

---

## 附录 A：快速排错

| 现象 | 最可能原因 |
|---|---|
| HTTP 启动即退出 2，提示「非回环，必须配置访问令牌」 | `bind` 不是回环地址且令牌为空。用 `--token-file`、环境变量 `OCR_QF_HTTP_TOKEN` 或 `--token` 提供，或把 `bind` 改回 `127.0.0.1` |
| HTTP 启动报「无法读取令牌文件」 | `--token-file` 指向的路径不存在或无读取权限（退出码 2） |
| HTTP 启动即退出 2，提示「令牌长度不足 8 位」 | 令牌太短，换更长的随机串 |
| HTTP 启动报「无效地址」 | `--bind` 只支持 IPv4，`::1` 不可用 |
| `401` 但确认带了令牌 | 检查是否用了 `X-OCR-QF-Token` 头（查询串方式不做 URL 解码，特殊字符会失配） |
| `503` | 并发超过 16 连接。降低并发或重试 |
| `413` | 请求体超 16 MB。压缩图片或降分辨率 |
| `engine` 传 `onnx` 报「未知引擎」 | 使用了 2026-12-08 之前的构建（当时 HTTP 侧漏了索引 3） |
| DLL 返回 `2` | 未调用 `ocr_qf_init`；或 `out` 缓冲区为空；或 `config.ini` 的 `external.dll.enabled=0`（见第 5 节） |
| DLL 输出不是合法 JSON | 缓冲区不足被截断。比较 `out_len` 与 `out_size`，不足则按 `out_len` 重新分配 |
| DLL 找不到模型 / 引擎 | DLL 未与 `runtime/`、`engines/`、`assets/` 同目录部署 |
| CLI 退出 7 | 文件不存在，或剪贴板无对应格式（图片要 `CF_DIB`，文字要 `CF_UNICODETEXT`） |
| 首次 OCR 特别慢（2–10 s） | 引擎懒加载。常驻模式（HTTP / DLL）后续调用会复用 |