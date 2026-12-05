# OCR_qf 任务2：HTTP API 服务（`ocr_qf_http.exe`）使用说明

> 本文档只覆盖**任务2**（HTTP API 服务）。任务1（CLI）见 `docs/CLI_USAGE.md`；任务3（DLL）完成后再合并整理。
>
> 代码位置：`http/main.cpp`（+ 复用 `core/cli_utils.{hpp,cpp}`）
> 构建产物：`build/ocr_qf_http.exe`

---

## 1. 设计定位

`ocr_qf_http.exe` 是一个**独立于 GUI** 的常驻 HTTP 服务进程。与 CLI 一样只链接核心逻辑层：

```
OCR_qf.exe（GUI）：  core + engines + app/main.cpp + EUI-NEO
ocr_qf_cli.exe：    core + engines   ← 一次性进程
ocr_qf_http.exe：   core + engines   ← 常驻服务，引擎热缓存 + 多线程并发
```

HTTP 服务用 **Winsock 原生 socket** 手写了一个轻量 RESTful 服务，**零外部依赖**（只链接 `ws2_32.lib` + `winhttp.lib`），不引入任何第三方 HTTP 库。

**与 CLI 的核心区别：引擎常驻。**

| 对比项 | CLI | HTTP |
|---|---|---|
| 引擎生命周期 | 每次调用重新 `start()`，用完 `stop()` | 首次请求时启动一次，之后常驻，**热缓存** |
| 并发 | 无（每次是独立进程） | 每个连接一个线程，引擎用 `std::mutex` 互斥保护 |
| 启动开销 | 每次 0.3–10s（tiny/paddle 初始化；onnx 约 0.3s 冷启动） | 只有第一次请求慢，之后直接复用 |
| 调用方式 | `subprocess` 起进程 | `curl` / `fetch` / `requests` 发 HTTP 请求 |

---

## 2. 为什么做成常驻服务

### 好处

| 好处 | 说明 |
|---|---|
| **引擎热缓存** | OCR 引擎只在第一次请求时启动（tiny 约 2–5s、paddle 约 3–10s、onnx 约 0.3s），之后所有请求复用同一实例，单次识别不再叠加初始化开销。 |
| **真正并发** | 每个 HTTP 连接分配一个处理线程；OCR 识别由 `std::mutex` 串行化（引擎本身非线程安全），但**翻译、网络 I/O 完全并行**，多线程吞吐明显高于"每次 fork 进程"的 CLI。 |
| **标准 HTTP 接口** | 任何语言 / 前端 / 手机 / 浏览器都能调用（CORS `Access-Control-Allow-Origin: *` 已开，网页 JS 可直接 `fetch`）。 |
| **进程隔离** | 与 GUI 完全独立；服务崩溃不影响 GUI，反之亦然。 |
| **异常隔离** | 单个请求线程内的异常被 `try/catch` 捕获并转为 500 响应，**不会杀死服务进程**（已验证：人为触发异常后服务存活并继续处理请求）。 |
| **数据竞争防护** | 每个请求使用 `g_cfg` 的**本地副本**修改引擎/语言参数，不触碰全局配置，并发请求互不污染。 |
| **零外部依赖** | 只依赖 Winsock（`ws2_32`）+ WinHTTP，无需安装任何第三方库，部署就是一个 exe + 运行时依赖。 |

### 坏处 / 局限

| 局限 | 说明 |
|---|---|
| **引擎互斥串行** | 多个 OCR 请求排队通过同一引擎实例（`std::mutex`），OCR 本身不并行；高吞吐场景需要多实例或多端口。 |
| **需手动常驻** | 服务是普通进程，需要手动启动（或挂成 Windows 服务/计划任务）；无开机自启、无守护重启机制。 |
| **无鉴权** | 默认只监听 `127.0.0.1`（本机）；若 `--bind 0.0.0.0` 暴露到网络则**没有任何认证/限流**，不要直接暴露公网。 |
| **无 keep-alive** | 每请求 `Connection: close`，短连接模式；高频小请求场景开销略高（对本项目的大图请求影响很小）。 |
| **无 TLS/HTTPS** | 仅 HTTP 明文；局域网内使用可接受，跨网段需自行套隧道或 VPN。 |
| **请求体上限 32 MB** | `recvAll` 限制 32 MB；base64 后的大图（原图约 ≤ 24 MB）在限内，超大图会解析失败。 |
| **接收超时 30 s** | 大 base64 上传慢于 30 s 会断开（实测 6MB 大图正常）。 |
| **内存随请求累积** | 引擎常驻 + 每请求临时对象，长时间高负载下内存高于 CLI 一次性模式。 |
| **配置不热更新** | 配置在启动时读取一次；修改 `config.ini` 需重启服务（但每请求可用 JSON 字段覆盖引擎/语言参数）。 |
| **部署体积** | `build/` 需同时维护 `OCR_qf.exe`、`ocr_qf_cli.exe`、`ocr_qf_http.exe`，共享同一份运行时依赖（`runtime/python/`、`assets/models/`、`engines/paddle/`、`engines/onnx/` + `onnxruntime.dll`）。 |

> 这些局限正是**任务3（DLL）**可以补充的方向：内嵌到宿主进程，连"手动常驻"都不需要。

---

## 3. 启动与命令行

```bash
ocr_qf_http.exe [--port <n>] [--bind <ip>] [--config <path>]
```

| 参数 | 说明 | 默认 |
|---|---|---|
| `--port <n>` | 监听端口 | `config.ini` 的 `external.http.port`（缺省 `8080`） |
| `--bind <ip>` | 监听地址 | `config.ini` 的 `external.http.bind`（缺省 `127.0.0.1`，仅本机） |
| `--config <path>` | 配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |

> **端口/地址可在 GUI「外部入口」页修改**：`external.http.port` / `external.http.bind` 写入 `config.ini`，服务启动时读取为默认值；命令行 `--port` / `--bind` 显式传参时优先覆盖。改配置后需重启服务生效。端口冲突时服务报 `bind 失败（端口被占用？）` 退出，改端口即可。

启动成功时 stdout 打印：

```
OCR_qf HTTP API 已启动：http://127.0.0.1:8080
引擎: tiny  翻译后端: mymemory
```

退出码：`0` 帮助；`2` 参数错误（端口越界、未知参数、无效地址）；`1` socket/WSA 初始化失败或端口被占用。

---

## 4. 路由

| 方法 | 路由 | 说明 |
|---|---|---|
| `GET` | `/health` | 健康检查 + 当前引擎/后端/翻译开关状态 |
| `POST` | `/ocr` | 图片 OCR（base64） |
| `POST` | `/translate` | 纯文本翻译 |
| `POST` | `/ocr_translate` | 图片 OCR + 翻译（组合） |
| `OPTIONS` | `*` | CORS 预检 |
| 其他 | — | `404 Not Found` |

---

## 5. 请求体（JSON）

| 字段 | 适用路由 | 说明 | 默认 |
|---|---|---|---|
| `image_base64` | `/ocr`、`/ocr_translate` | base64 编码的 PNG/BMP（**必填**） | — |
| `text` | `/translate` | 待翻译文本（**必填**） | — |
| `engine` | `/ocr`、`/ocr_translate` | `tiny` \| `paddle` \| `ai` \| `onnx`（`onnx` = 原生 C++ ONNX Runtime） | 读 `config.ini` |
| `backend` | `/translate` | `mymemory` \| `onlineapi` \| `localhttp` \| `llamacpp` | 读 `config.ini` |
| `source_lang` | 全部 | 源语言（如 `auto` / `en` / `zh-CN`） | 读 `config.ini` |
| `target_lang` | 全部 | 目标语言（如 `zh-CN` / `en`） | 读 `config.ini` |
| `translate` | `/ocr` | bool，`/ocr` 是否附带翻译 | `false` |

> 每个请求的字段只作用于**该请求的本地配置副本**，不会改变服务全局配置。

### 响应（成功，HTTP 200）

**`GET /health`**

```json
{"ok":true,"status":"ok","engine":"tiny","translate_backend":"mymemory","translate_enabled":true}
```

**`POST /ocr` / `/ocr_translate`**

```json
{
  "ok": true,
  "engine": "paddle",
  "translate_backend": "mymemory",
  "original_text": "识别文本（块间换行拼接）",
  "blocks": [{"text": "块1", "confidence": 0.912, "box": [x, y, w, h]}, ...],
  "has_confidence": true,
  "confidence": 0.912,
  "translated_text": "翻译结果（未翻译/失败时为空串）",
  "translation_ok": false,
  "translation_error": "翻译失败原因（成功时为空串）",
  "ocr_ms": 342,
  "translate_ms": 0
}
```

**`POST /translate`**

```json
{
  "ok": true,
  "backend": "mymemory",
  "original_text": "原文",
  "translated_text": "译文",
  "source_lang": "auto",
  "target_lang": "zh-CN",
  "translate_ms": 412
}
```

### 错误响应

| 场景 | HTTP 状态 | `error_code` | 说明 |
|---|---|---|---|
| 缺 `image_base64` / `text`、解码失败、未知引擎/后端、body 不完整 | `400 Bad Request` | `400` | 请求本身有问题 |
| 未知路由 | `404 Not Found` | `404` | — |
| 引擎启动失败 / OCR 识别失败 / 处理线程异常 | `500 Internal Server Error` | `500` | 服务内部错误，**服务进程存活** |
| 翻译失败（识别成功，译文为空） | `200 OK` | — | 识别数据完整返回，`translation_ok:false` + `translation_error` |
| `/translate` 翻译失败 | `502 Bad Gateway` | `502` | 上游翻译服务失败 |

所有失败响应体均为 `{"ok":false,"error":"<原因>","error_code":<int>}`。

---

## 6. 调用示例

### curl

```bash
# 健康检查
curl http://127.0.0.1:8080/health

# 图片 OCR（base64 从文件生成）
B64=$(base64 -w 0 shot.png)
curl -s -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"paddle\"}"

# onnx 引擎（原生 C++ ONNX Runtime，无 Python 子进程）
curl -s -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"onnx\"}"

# 纯文本翻译
curl -s -X POST http://127.0.0.1:8080/translate \
  -d '{"text":"你好世界","backend":"mymemory","target_lang":"en"}'

# OCR + 翻译
curl -s -X POST http://127.0.0.1:8080/ocr_translate \
  -d "{\"image_base64\":\"$B64\",\"target_lang\":\"en\"}"
```

### Python

```python
import base64, json, urllib.request

def post(url, payload):
    req = urllib.request.Request(
        url, data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"})
    return json.loads(urllib.request.urlopen(req, timeout=120).read())

with open("shot.png", "rb") as f:
    b64 = base64.b64encode(f.read()).decode("ascii")

r = post("http://127.0.0.1:8080/ocr", {"image_base64": b64, "engine": "paddle"})
print(r["original_text"], r["confidence"])
```

### 浏览器 JS（CORS 已开放）

```js
const r = await fetch("http://127.0.0.1:8080/health");
const j = await r.json();
```

---

## 7. 配置要点

- **启动时读取** `exe 目录/config.ini`（`--config` 可覆盖）；启动后不热更新，改配置需重启。
- **端口/地址**：默认取 `external.http.port`（8080）/ `external.http.bind`（127.0.0.1）；命令行 `--port` / `--bind` 显式传参时优先覆盖。可在 GUI「外部入口」页修改，避免端口冲突。
- **每请求覆盖**：JSON 字段 `engine` / `backend` / `source_lang` / `target_lang` / `translate` 只作用于当前请求的本地副本。
- **Python 回退**：与 CLI 一致，`runtime/python/Scripts/python.exe` 优先，缺失时回退 `E:/Functional/ppocr_venv/Scripts/python.exe`。
- **引擎初始化**：首次 OCR 请求触发 `start()`（2–10s）；此后常驻复用。
- **并发模型**：accept 循环 + 每连接一个 detached 线程；OCR 识别由 `g_session`（`OcrSession`）内部互斥锁串行化，其余并行。

---

## 8. 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `--help` / 未知参数 / 端口越界 | 帮助 / exit 2 | ✅ |
| `GET /health` | 200 + 引擎/后端状态 JSON | ✅ |
| `POST /ocr` 真实截图（paddle） | 200，识别块 + 置信度 | ✅ |
| `POST /ocr_translate` | 200，识别 + 翻译字段齐全 | ✅ |
| `POST /translate` 中文→英文 | 200 + `translated_text` | ✅ |
| 缺 `image_base64` / 未知引擎 / 未知路由 | 400 / 404 + `error_code` | ✅ |
| 翻译失败（无外网） | 200 + `translation_ok:false` + `translation_error` | ✅ |
| 6 MB 大图上传（文件传 body） | 200，完整识别（71 块，置信度 0.912） | ✅ |
| 并发 5 × `/health` | 全部 200，互不干扰 | ✅ |
| 请求处理线程抛异常 | 500 响应，**服务进程存活**并继续处理后续请求 | ✅ |
