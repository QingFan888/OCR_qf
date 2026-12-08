// http/main.cpp
// OCR_qf HTTP API 服务（ocr_qf_http.exe）
//
// 独立于 GUI（不链接 EUI-NEO），复用 core / engines 的 OCR + 翻译能力。
// 用 Winsock 原生 socket 实现一个轻量 RESTful HTTP 服务（零外部依赖）。
//
// 路由：
//   GET  /health          健康检查 + 引擎状态
//   POST /ocr             图片 OCR（base64）
//   POST /translate       文本翻译
//   POST /ocr_translate   图片 OCR + 翻译（组合）
//   OPTIONS *             CORS 预检
//
// 请求体（JSON）字段：
//   image_base64   base64 编码的 PNG/BMP
//   text           待翻译文本
//   engine         tiny | paddle | ai（默认读 config.ini）
//   backend        mymemory | onlineapi | localhttp | llamacpp（默认读 config.ini）
//   source_lang    源语言（默认读 config.ini）
//   target_lang    目标语言（默认读 config.ini）
//   translate      bool，是否执行翻译（/ocr 用）
//
// 响应（JSON）：
//   成功：{ ok:true, ..., original_text, blocks[], translated_text, translation_ok, ... }
//   失败：{ ok:false, error:"...", error_code: <int> }
//
// 用法：
//   ocr_qf_http.exe --port 8080 [--config config.ini] [--bind 127.0.0.1]
//   ocr_qf_http.exe --help
//
// 必须：定义 WIN32_LEAN_AND_MEAN 并先包含 winsock2.h / ws2tcpip.h，
// 避免 windows.h 引入旧版 winsock.h 导致 ws2tcpip.h 结构体冲突。
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <chrono>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "config/app_config.hpp"
#include "core/session.hpp"
#include "core/cli_utils.hpp"
#include "core/json_parse.hpp"

#pragma comment(lib, "ws2_32.lib")

namespace {

// ── 服务配置 ──
struct ServerConfig {
    int port = 8080;
    std::string bind = "127.0.0.1";  // 默认只监听本机
    std::string configPath;          // --config
    std::string token;               // 访问令牌（--token，优先级高于配置值）
};

// ── 并发上限（2026-12-08，P0-1）──
// 旧实现每连接一个 std::thread 且无上限，简单的连接洪水即可耗尽线程/内存。
// 用信号量限流：超出上限的连接立即回 503 并关闭，不排队（排队会放大占用）。
constexpr int kMaxConcurrentConns = 16;
std::atomic<int> g_activeConns{0};

// ── 回环地址判定 ──
// 只有回环绑定才允许「无令牌」运行；0.0.0.0 / 局域网 IP 一律要求令牌。
bool isLoopbackBind(const std::string& bind) {
    return bind == "127.0.0.1" || bind == "localhost" || bind == "::1";
}

void printHelp() {
    const std::string h =
        "OCR_qf HTTP API 服务\n"
        "用法: ocr_qf_http.exe --port <port> [--bind <ip>] [--token <t>] [--config <path>]\n"
        "\n"
        "路由:\n"
        "  GET  /health          健康检查（无需令牌）\n"
        "  POST /ocr             图片 OCR（JSON: image_base64, engine, target_lang, translate）\n"
        "  POST /translate       文本翻译（JSON: text, backend, source_lang, target_lang）\n"
        "  POST /ocr_translate   图片 OCR + 翻译\n"
        "\n"
        "选项:\n"
        "  --port <n>        监听端口（默认取 config.ini 的 external.http.port，缺省 8080）\n"
        "  --bind <ip>       监听地址（默认取 config.ini 的 external.http.bind，缺省 127.0.0.1，仅本机）\n"
        "  --token <t>       访问令牌（默认取 config.ini 的 external.http.token）\n"
        "                    非回环 bind（0.0.0.0 / 局域网 IP）时必须提供，否则拒绝启动\n"
        "  --config <path>   配置文件（默认 exe 目录/config.ini）\n"
        "  --help            显示帮助\n"
        "\n"
        "认证（非回环绑定时强制）:\n"
        "  除 GET /health 与 OPTIONS 预检外，所有请求须携带令牌，二者之一：\n"
        "    请求头  X-OCR-QF-Token: <token>\n"
        "    查询串  ?token=<token>\n";
    ocr_qf::cli::print(h);
}

// ── base64 解码 ──
std::vector<unsigned char> base64Decode(const std::string& in) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;  // '=' 或换行 → 忽略
    };
    std::vector<unsigned char> out;
    int buf = 0, bits = 0;
    for (char c : in) {
        int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

// ── 请求体上限 ──
// 一张 4K 截图 PNG 约 2~8MB，base64 后约 ×1.37；16MB 已覆盖极端场景。
// 超限直接 413，避免单请求吃掉过多内存（2026-12-08，P0-2）。
constexpr size_t kMaxBodyBytes = 16ull * 1024 * 1024;

// ── JSON 请求体 ──
// 旧的「子串查找」实现（json.find("\"" + key + "\"")）存在正确性缺陷：
// 字段名互为子串时会误命中（"my_image_base64" 里的 "image_base64"）、
// 字符串值内部的同名文本也会被当作键。现改用 core/json_parse.hpp 的
// 递归下降解析器，只认「处于对象键位置」的键（P0-3）。
//
// 一个请求体只解析一次，结果按引用传递给各路由处理函数。
struct ParsedBody {
    bool ok = false;              // 语法是否合法（false → 400）
    std::unordered_map<std::string, std::string> values;
    std::string error;            // 解析失败原因（记日志用，不回客户端）
};

ParsedBody parseBody(const std::string& body) {
    ParsedBody r;
    auto pr = ocr_qf::json::parseFlatObject(body);
    if (!pr.valid) {
        r.error = pr.error;
        return r;
    }
    r.ok = true;
    r.values = std::move(pr.values);
    return r;
}

// 从已解析的请求体中取字段（未找到或 null → 空串）。
std::string jsonField(const ParsedBody& body, const std::string& key) {
    return ocr_qf::json::findValue(body.values, key);
}

// 在 headers 中大小写不敏感地查找以 name 开头、且位于行首的子串。
// 返回起始位置；未找到返回 npos。
// 注意：HTTP 头名按 RFC 7230 大小写不敏感，客户端实际发送的可能是
// "Content-Length" / "CONTENT-LENGTH" 等任意大小写组合。
// 实现：逐位置扫描，在每个位置做大小写不敏感比对 + 行首校验。
// （不能用 std::string::find 做候选定位——它是精确匹配，大小写不同就找不到。）
size_t findHeaderLineStart(const std::string& headers, const std::string& name) {
    if (name.empty()) return std::string::npos;
    for (size_t p = 0; p + name.size() <= headers.size(); ++p) {
        // 行首校验：p == 0 或前一字符是 '\n'
        if (p != 0 && headers[p - 1] != '\n') continue;
        // 大小写不敏感比对
        bool hit = true;
        for (size_t k = 0; k < name.size(); ++k) {
            if (static_cast<char>(tolower(static_cast<unsigned char>(headers[p + k])))
                != static_cast<char>(tolower(static_cast<unsigned char>(name[k])))) {
                hit = false; break;
            }
        }
        if (hit) return p;
    }
    return std::string::npos;
}

// 解析 Content-Length。
// 返回值三态：
//   >=0  合法长度（0 表示无请求体）；
//   -1   缺失（无 Content-Length 头）——按「无 body」处理；
//   -2   声明了但非法（非数字 / 负数 / 超 16MB 上限）——调用方回 400/413。
//
// 旧实现用 atol 且不校验范围：负值与超大值都会原样进入后续长度计算，
// 其中 len + hdrEnd + 4 为负时转 size_t 会变成巨大值（P0-2 的 UB 来源）。
long contentLength(const std::string& headers) {
    const size_t p = findHeaderLineStart(headers, "content-length");
    if (p == std::string::npos) return -1;   // 头缺失
    const size_t colon = headers.find(':', p);
    if (colon == std::string::npos) return -2;
    // 跳过冒号后的空白，取纯数字串再转换（atol 会静默接受 "12abc"）
    size_t i = colon + 1;
    while (i < headers.size() && (headers[i] == ' ' || headers[i] == '\t')) ++i;
    if (i >= headers.size() || !isdigit(static_cast<unsigned char>(headers[i]))) return -2;
    size_t j = i;
    while (j < headers.size() && isdigit(static_cast<unsigned char>(headers[j]))) ++j;
    const std::string num = headers.substr(i, j - i);
    // 防溢出：位数超过 10 位必然超出 16MB 上限，直接判非法
    if (num.size() > 10) return -2;
    long v = 0;
    for (char c : num) v = v * 10 + (c - '0');
    if (v < 0) return -2;                                  // 溢出回绕
    if (static_cast<unsigned long long>(v) > kMaxBodyBytes) return -2;
    return v;
}

// ── 常驻会话（OCR / 翻译逻辑全部收敛到 core/session.cpp）──
// OcrSession 内部 mtx_ 已保证线程安全，外层无需再加锁（避免锁顺序死锁）。
ocr_qf::OcrSession g_session;
ocr_qf::AppConfig g_cfg;

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;          // path 中 '?' 之后的部分（用于 ?token= 兜底）
    std::string headers;        // 原始请求头（用于 X-OCR-QF-Token 校验）
    std::string body;
    // Content-Length 非法（负数 / 超上限 / 非数字）时置位，调用方回 413/400。
    bool bodyTooLarge = false;
    bool bodyMalformed = false;
};

// 从请求头文本中取指定头的值（大小写不敏感，值去首尾空白）。
// 用于提取 X-OCR-QF-Token 等自定义头；未找到返回空串。
// 复用 findHeaderLineStart 做「行首 + 大小写不敏感」定位，
// 避免手写循环里「内层未命中但 p 残留旧值」的误判。
std::string headerValue(const std::string& headers, const std::string& name) {
    const size_t p = findHeaderLineStart(headers, name);
    if (p == std::string::npos) return {};
    const size_t colon = headers.find(':', p + name.size());
    if (colon == std::string::npos) return {};
    size_t i = colon + 1;
    while (i < headers.size() && (headers[i] == ' ' || headers[i] == '\t')) ++i;
    // 值结束于当前行末尾（\r 或 \n），而非 headers 末尾——headers 包含后续所有头
    size_t j = i;
    while (j < headers.size() && headers[j] != '\r' && headers[j] != '\n') ++j;
    // 去掉尾部空白
    while (j > i && (headers[j - 1] == ' ' || headers[j - 1] == '\t')) --j;
    return headers.substr(i, j - i);
}

// 从查询串中提取指定参数（极简：按 & 分割，取 name= 后的原文，不做 URL 解码——
// 令牌由命令行/配置提供，不含需要转义的字符）。
std::string queryParam(const std::string& query, const std::string& name) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string kv = (amp == std::string::npos) ? query.substr(pos)
                                                   : query.substr(pos, amp - pos);
        size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == name) return kv.substr(eq + 1);
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

// 令牌校验：请求头 X-OCR-QF-Token 优先，其次查询串 ?token=。
// 比较用「定长逐字节」而非 std::string==，避免长度泄露之外的时序侧信道
//（本地服务威胁模型下这不是强需求，但成本为零）。
bool tokenOk(const std::string& expected, const std::string& headers,
             const std::string& query) {
    std::string got = headerValue(headers, "X-OCR-QF-Token");
    if (got.empty()) got = queryParam(query, "token");
    if (got.size() != expected.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < got.size(); ++i)
        diff |= static_cast<unsigned char>(got[i] ^ expected[i]);
    return diff == 0;
}

// 从原始字节中分离请求行 + headers + body
bool parseRequest(const std::vector<unsigned char>& raw, HttpRequest& req) {
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    size_t hdrEnd = s.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return false;
    std::string head = s.substr(0, hdrEnd);
    std::string body = s.substr(hdrEnd + 4);

    size_t lineEnd = head.find("\r\n");
    std::string line = (lineEnd == std::string::npos) ? head : head.substr(0, lineEnd);
    size_t sp1 = line.find(' ');
    if (sp1 == std::string::npos) return false;
    size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return false;
    req.method = line.substr(0, sp1);
    const std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    // 拆分 path 与 query（GET /health?token=xxx 形态）
    const size_t qm = target.find('?');
    if (qm == std::string::npos) {
        req.path = target;
    } else {
        req.path = target.substr(0, qm);
        req.query = target.substr(qm + 1);
    }
    std::string headers = (lineEnd == std::string::npos) ? std::string()
                                                         : head.substr(lineEnd + 2);
    req.headers = headers;

    // Content-Length：-1 缺失（无 body）；-2 声明了但非法
    const long len = contentLength(headers);
    if (len == -2) {
        // 声明了 Content-Length 但值非法：区分「超大」与「畸形」以便回准确状态码。
        // 判据：数字位数超过 10 位（必然超出 16MB）视为超大，其余为畸形。
        bool tooBig = false;
        const size_t p = findHeaderLineStart(headers, "content-length");
        if (p != std::string::npos) {
            const size_t c2 = headers.find(':', p);
            if (c2 != std::string::npos) {
                size_t d = c2 + 1;
                while (d < headers.size() && (headers[d] == ' ' || headers[d] == '\t')) ++d;
                size_t e = d;
                while (e < headers.size() && isdigit(static_cast<unsigned char>(headers[e]))) ++e;
                tooBig = (e - d) > 10;
            }
        }
        req.bodyTooLarge = tooBig;
        req.bodyMalformed = !tooBig;
        req.body = body;   // 收下已到达数据，交由调用方回错误码
        return true;
    }
    if (len > 0) {
        if (static_cast<long>(body.size()) < len) {
            req.bodyMalformed = true;   // body 未收全（recvAll 已保证收满才会到这）
            req.body = body;
            return true;
        }
        req.body = body.substr(0, static_cast<size_t>(len));
    } else {
        req.body = body;
    }
    return true;
}

std::string jsonError(const std::string& msg, int code) {
    std::string j = "{\"ok\":false,\"error\":" + ocr_qf::cli::jsonStr(msg)
              + ",\"error_code\":" + std::to_string(code) + "}";
    return j;
}

std::string httpResponse(const std::string& statusLine, const std::string& body) {
    std::string r = "HTTP/1.1 " + statusLine + "\r\n";
    r += "Content-Type: application/json; charset=utf-8\r\n";
    r += "Access-Control-Allow-Origin: *\r\n";
    r += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    r += "Connection: close\r\n\r\n";
    r += body;
    return r;
}

// ── 各路由处理 ──
std::string handleHealth() {
    const auto& cfg = g_session.config();
    std::string j = "{\"ok\":true,\"status\":\"ok\",\"engine\":"
        + ocr_qf::cli::jsonStr(ocr_qf::engineName(cfg))
        + ",\"translate_backend\":" + ocr_qf::cli::jsonStr(ocr_qf::backendName(cfg))
        + ",\"translate_enabled\":" + std::string(cfg.enable_translate ? "true" : "false")
        + "}";
    return j;
}

std::string doOcr(const ParsedBody& body, bool withTranslate) {
    std::string b64 = jsonField(body, "image_base64");
    if (b64.empty()) return jsonError("缺少 image_base64", 400);
    std::vector<unsigned char> img = base64Decode(b64);
    if (img.empty()) return jsonError("image_base64 解码失败或为空", 400);

    // 请求级配置：本地副本承载本请求的覆盖项（engine/语种/翻译开关），
    // 经 recognize/translate 参数传入会话——不写全局基线配置，
    // 并发请求互不串扰（2026-12-08，P0-ARCH1）。
    ocr_qf::AppConfig cfg = g_cfg;

    std::string eng = jsonField(body, "engine");
    if (!eng.empty()) {
        bool ok = false;
        for (int k = 0; k < 3; ++k)
            if (eng == ocr_qf::kEngineNames[k]) { cfg.engine = static_cast<ocr_qf::EngineType>(k); ok = true; }
        if (!ok) return jsonError("未知引擎 '" + eng + "'", 400);
    }

    bool translate = withTranslate;
    std::string tr = jsonField(body, "translate");
    if (!tr.empty()) translate = (tr == "true");
    std::string src = jsonField(body, "source_lang");
    if (!src.empty()) cfg.source_lang = src;
    std::string tgt = jsonField(body, "target_lang");
    if (!tgt.empty()) cfg.target_lang = tgt;

    ocr_qf::SessionResult r = g_session.recognize(img, &cfg);
    if (!r.ok) {
        int code = (r.error_code == 5) ? 500 : 500;
        return jsonError(r.error, code);
    }

    // 翻译：门面内部复用常驻翻译器，失败不覆盖识别结果
    if (translate && !r.original_text.empty()) {
        ocr_qf::SessionResult t = g_session.translate(r.original_text, src, tgt, &cfg);
        r.translate_backend = t.translate_backend;
        r.translated_text = t.translated_text;
        r.translation_ok = t.translation_ok;
        r.translation_error = t.translation_error;
        r.translate_ms = t.translate_ms;
        r.total_ms += t.translate_ms;   // total_ms 含翻译耗时（P1-1）
    }
    return ocr_qf::toJson(r);
}

std::string doTranslate(const ParsedBody& body) {
    std::string text = jsonField(body, "text");
    if (text.empty()) return jsonError("缺少 text 字段", 400);

    ocr_qf::AppConfig cfg = g_cfg;
    std::string bk = jsonField(body, "backend");
    if (!bk.empty()) {
        bool ok = false;
        for (int k = 0; k < 4; ++k)
            if (bk == ocr_qf::kBackendNames[k]) { cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(k); ok = true; }
        if (!ok) return jsonError("未知翻译后端 '" + bk + "'", 400);
    }
    std::string src = jsonField(body, "source_lang");
    if (!src.empty()) cfg.source_lang = src;
    std::string tgt = jsonField(body, "target_lang");
    if (!tgt.empty()) cfg.target_lang = tgt;

    // 请求级配置经参数传入会话，不写全局基线（P0-ARCH1）
    ocr_qf::SessionResult r = g_session.translate(text, src, tgt, &cfg);

    // 翻译失败：仍返回 502 错误响应（与原 HTTP 契约一致）
    if (!r.translation_ok) return jsonError("翻译失败: " + r.error, 502);

    ocr_qf::SessionResult out;
    out.ok = true;
    out.translate_backend = ocr_qf::backendName(cfg);
    out.original_text = text;
    out.translated_text = r.translated_text;
    out.source_lang = cfg.source_lang;
    out.target_lang = cfg.target_lang;
    out.translate_ms = r.translate_ms;
    return ocr_qf::toTranslateJson(out);
}

// ── socket 读写 ──
// 读取完整请求（请求头 + 按 Content-Length 读取 body）。
// 返回 false 的三种情形：请求头未收全 / 超时或对端断开 / body 超出上限。
//
// 旧实现在 recv 返回 <=0（超时、对端关闭）时只是 break，函数末尾仍
// 无条件 return true，调用方会把「半截 body」当成完整请求继续解析
// （2026-12-08，P1-5）。现改为：只有「按声明长度收满」才算成功。
bool recvAll(SOCKET s, std::vector<unsigned char>& out, size_t maxLen, int timeoutMs) {
    // 设置接收超时
    DWORD to = static_cast<DWORD>(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));

    char buf[8192];
    std::string head;
    size_t hdrEnd = std::string::npos;

    // ── 阶段 1：读到 \r\n\r\n（请求头结束）──
    while (true) {
        if (head.size() > maxLen) return false;   // 头本身超限
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) return false;                 // 超时 / 对端关闭 / 错误
        head.append(buf, static_cast<size_t>(n));
        const size_t p = head.find("\r\n\r\n");
        if (p != std::string::npos) { hdrEnd = p; break; }
    }
    if (hdrEnd == std::string::npos) return false;

    // ── 阶段 2：按 Content-Length 读满 body ──
    const std::string headOnly = head.substr(0, hdrEnd);
    const long len = contentLength(headOnly);
    // len == -2：声明了 Content-Length 但值非法（超大/畸形/非数字）。
    // 此时不继续读 body，交给 parseRequest 判定错误码（413 / 400）。
    if (len == -2) {
        out.assign(head.begin(), head.end());
        return true;
    }
    // len == -1：无 Content-Length 头 → 无请求体，头即全部
    if (len == -1) {
        out.assign(head.begin(), head.end());
        return true;
    }
    const size_t need = static_cast<size_t>(len);
    const size_t headerBytes = hdrEnd + 4;
    size_t bodyHave = head.size() - headerBytes;
    while (bodyHave < need) {
        // 累计长度上限校验：head 已含请求头，故用 headerBytes + need 作界
        if (headerBytes + bodyHave > maxLen) return false;
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) return false;                 // 超时 / 断开 → 明确失败
        head.append(buf, static_cast<size_t>(n));
        bodyHave += static_cast<size_t>(n);
    }
    // 收满：截取「请求头 + 声明长度的 body」，忽略可能多收的尾部字节
    out.assign(head.begin(), head.begin() + headerBytes + need);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    ServerConfig sc;
    // 记录命令行是否显式传了 --port / --bind：未传时采用 config.ini 中的
    // external.http.port / external.http.bind（由 UI「外部入口」页维护）。
    bool portFromCli = false, bindFromCli = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* n) -> std::string {
            if (i + 1 >= argc) { ocr_qf::cli::print("错误: 参数 " + std::string(n) + " 缺少值\n"); return {}; }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") { printHelp(); return 0; }
        else if (a == "--port") {
            std::string v = need("--port");
            if (v.empty()) return 2;
            sc.port = atoi(v.c_str());
            portFromCli = true;
            if (sc.port <= 0 || sc.port > 65535) { ocr_qf::cli::print("错误: 端口超出范围\n"); return 2; }
        }
        else if (a == "--bind") {
            std::string v = need("--bind");
            if (v.empty()) return 2;
            sc.bind = v;
            bindFromCli = true;
        }
        else if (a == "--token") {
            std::string v = need("--token");
            if (v.empty()) return 2;
            sc.token = v;
        }
        else if (a == "--config") {
            std::string v = need("--config");
            if (v.empty()) return 2;
            sc.configPath = v;
        }
        else { ocr_qf::cli::print("错误: 未知参数 '" + a + "'\n"); return 2; }
    }

    // ── 加载配置（统一由门面处理）──
    const std::string base = ocr_qf::cli::exeDir();
    g_cfg = ocr_qf::loadRuntimeConfig(base, sc.configPath);
    g_session.setConfig(g_cfg);

    // ── 服务地址：config.ini 的 external.http.port/bind 作为默认值，
    // 命令行 --port / --bind 优先级更高（仅当显式传参时才覆盖）。──
    if (!portFromCli) {
        const int p = atoi(g_cfg.external_http_port.c_str());
        if (p > 0 && p <= 65535) sc.port = p;
    }
    if (!bindFromCli && !g_cfg.external_http_bind.empty()) {
        sc.bind = g_cfg.external_http_bind;
    }
    // 令牌同理：--token 优先于 config.ini 的 external.http.token
    if (sc.token.empty()) sc.token = g_cfg.external_http_token;

    // ── 认证策略（2026-12-08，P0-1，fail-closed）──
    // 回环绑定：令牌可选（本机进程间调用，无网络暴露面）；
    // 非回环绑定：必须配置令牌，否则拒绝启动。理由——服务无用户体系，
    // 一旦绑到 0.0.0.0 又无令牌，局域网内任何设备都能调用 /ocr 与 /translate，
    // 后者还会携带 translate.online_api_key 走后端，等于借本机的 API 额度。
    const bool requireToken = !isLoopbackBind(sc.bind);
    if (requireToken && sc.token.empty()) {
        ocr_qf::cli::print(
            "错误: 绑定地址 " + sc.bind + " 非回环，必须配置访问令牌后启动。\n"
            "      请设置 config.ini 的 external.http.token，或启动时加 --token <t>；\n"
            "      若只需本机访问，请把 external.http.bind 改回 127.0.0.1。\n");
        return 2;
    }
    // 令牌过短视为弱口令（拒绝启动，避免形同虚设）
    if (!sc.token.empty() && sc.token.size() < 8) {
        ocr_qf::cli::print("错误: 访问令牌长度不足 8 位，请更换更长的随机串\n");
        return 2;
    }

    // ── Winsock 初始化 ──
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        ocr_qf::cli::print("WSAStartup 失败\n");
        return 1;
    }

    SOCKET srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) { ocr_qf::cli::print("socket 创建失败\n"); return 1; }

    int reuse = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(sc.port));
    if (inet_pton(AF_INET, sc.bind.c_str(), &addr.sin_addr) != 1) {
        ocr_qf::cli::print("错误: 无效地址 '" + sc.bind + "'\n");
        return 2;
    }
    if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ocr_qf::cli::print("bind 失败（端口 " + std::to_string(sc.port) + " 被占用？）\n");
        return 1;
    }
    if (listen(srv, 16) != 0) { ocr_qf::cli::print("listen 失败\n"); return 1; }

    ocr_qf::cli::print("OCR_qf HTTP API 已启动：http://" + sc.bind + ":" + std::to_string(sc.port) + "\n");
    ocr_qf::cli::print("引擎: " + ocr_qf::engineName(g_cfg)
        + "  翻译后端: " + ocr_qf::backendName(g_cfg) + "\n");
    if (requireToken) {
        ocr_qf::cli::print("认证: 已启用（除 /health 与 OPTIONS 外，须带 X-OCR-QF-Token 头或 ?token= 参数）\n");
    } else {
        ocr_qf::cli::print("认证: 未启用（仅回环绑定，本机可访问）\n");
    }
    ocr_qf::cli::print("并发上限: " + std::to_string(kMaxConcurrentConns) + " 连接\n");

    // ── 接受循环 ──
    std::atomic<bool> running{true};
    while (running.load()) {
        SOCKET c = accept(srv, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;

        // ── 并发限流（P0-1）：超限直接回 503 并关闭，不排队 ──
        if (g_activeConns.load() >= kMaxConcurrentConns) {
            const std::string resp = httpResponse("503 Service Unavailable",
                jsonError("并发连接数已达上限，请稍后重试", 503));
            const char* p = resp.data();
            int sent = 0;
            while (sent < static_cast<int>(resp.size())) {
                const int n = send(c, p + sent, static_cast<int>(resp.size()) - sent, 0);
                if (n <= 0) break;
                sent += n;
            }
            closesocket(c);
            continue;
        }
        g_activeConns.fetch_add(1);

        std::thread([c, &sc, requireToken]() {
            // 连接线程结束（含异常路径）时归还计数
            struct Guard {
                std::atomic<int>* n;
                ~Guard() { n->fetch_sub(1); }
            } guard{&g_activeConns};

            std::vector<unsigned char> raw;
            if (!recvAll(c, raw, kMaxBodyBytes, 30000)) {
                closesocket(c);
                return;
            }
            HttpRequest req;
            std::string respBody;
            std::string status = "200 OK";
            try {
                if (!parseRequest(raw, req)) {
                    status = "400 Bad Request";
                    respBody = jsonError("无法解析 HTTP 请求", 400);
                } else if (req.bodyTooLarge) {
                    status = "413 Payload Too Large";
                    respBody = jsonError("请求体超过上限 16MB", 413);
                } else if (req.bodyMalformed) {
                    status = "400 Bad Request";
                    respBody = jsonError("Content-Length 非法或请求体未收全", 400);
                } else if (req.method == "OPTIONS") {
                    // CORS 预检不带业务数据，无需认证
                    respBody = "{\"ok\":true}";
                } else if (requireToken && req.path != "/health"
                           && !tokenOk(sc.token, req.headers, req.query)) {
                    status = "401 Unauthorized";
                    respBody = jsonError("缺少或无效的访问令牌", 401);
                } else if (req.method == "GET" && req.path == "/health") {
                    respBody = handleHealth();
                } else if (req.method == "POST" && req.path == "/ocr") {
                    const ParsedBody pb = parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doOcr(pb, false);
                } else if (req.method == "POST" && req.path == "/ocr_translate") {
                    const ParsedBody pb = parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doOcr(pb, true);
                } else if (req.method == "POST" && req.path == "/translate") {
                    const ParsedBody pb = parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doTranslate(pb);
                } else {
                    status = "404 Not Found";
                    respBody = jsonError("未知路由 " + req.method + " " + req.path, 404);
                }
            } catch (const std::exception& e) {
                // 引擎子进程 / 翻译器抛出的异常不能杀死服务进程：
                // 转成 500 响应，服务继续存活。
                status = "500 Internal Server Error";
                respBody = jsonError(std::string("内部错误: ") + e.what(), 500);
                ocr_qf::cli::print("请求处理异常: " + std::string(e.what()) + "\n");
            }
            std::string resp = httpResponse(status, respBody);
            const char* p = resp.data();
            int sent = 0;
            while (sent < static_cast<int>(resp.size())) {
                int n = send(c, p + sent, static_cast<int>(resp.size() - sent), 0);
                if (n <= 0) break;
                sent += n;
            }
            closesocket(c);
        }).detach();
    }

    closesocket(srv);
    WSACleanup();
    return 0;
}
