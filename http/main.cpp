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
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config/app_config.hpp"
#include "core/session.hpp"
#include "core/cli_utils.hpp"

#pragma comment(lib, "ws2_32.lib")

namespace {

// ── 服务配置 ──
struct ServerConfig {
    int port = 8080;
    std::string bind = "127.0.0.1";  // 默认只监听本机
    std::string configPath;          // --config
};

void printHelp() {
    const std::string h =
        "OCR_qf HTTP API 服务\n"
        "用法: ocr_qf_http.exe --port <port> [--bind <ip>] [--config <path>]\n"
        "\n"
        "路由:\n"
        "  GET  /health          健康检查\n"
        "  POST /ocr             图片 OCR（JSON: image_base64, engine, target_lang, translate）\n"
        "  POST /translate       文本翻译（JSON: text, backend, source_lang, target_lang）\n"
        "  POST /ocr_translate   图片 OCR + 翻译\n"
        "\n"
        "选项:\n"
        "  --port <n>        监听端口（默认取 config.ini 的 external.http.port，缺省 8080）\n"
        "  --bind <ip>       监听地址（默认取 config.ini 的 external.http.bind，缺省 127.0.0.1，仅本机）\n"
        "  --config <path>   配置文件（默认 exe 目录/config.ini）\n"
        "  --help            显示帮助\n";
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

// ── 极简 JSON 字符串字段提取 ──
// 在 JSON 对象字符串中找到 "key" 对应的值：
//   - 字符串值：返回带引号内的原文（已解码 \" \n \\ 等常见转义）
//   - 布尔值：返回 "true"/"false"
//   - 其他/缺失：返回空串
std::string jsonField(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return {};
    // 跳到冒号
    size_t i = p + pat.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    if (i >= json.size() || json[i] != ':') return {};
    ++i;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    if (i >= json.size()) return {};
    char c0 = json[i];
    if (c0 == 't' || c0 == 'f') {  // 布尔
        size_t j = i;
        while (j < json.size() && isalnum(static_cast<unsigned char>(json[j]))) ++j;
        return json.substr(i, j - i);
    }
    if (c0 == '"') {  // 字符串
        ++i;
        std::string out;
        for (; i < json.size(); ++i) {
            char c = json[i];
            if (c == '\\' && i + 1 < json.size()) {
                char nx = json[i + 1];
                switch (nx) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case '"': out += '"';  break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/';   break;
                    default: out += nx;    break;
                }
                ++i;
            } else if (c == '"') {
                return out;
            } else {
                out += c;
            }
        }
        return out;  // 未闭合，返回已解析部分
    }
    return {};
}

// 解析 Content-Length
long contentLength(const std::string& headers) {
    size_t p = headers.find("Content-Length");
    if (p == std::string::npos) return 0;
    size_t colon = headers.find(':', p);
    if (colon == std::string::npos) return 0;
    return atol(headers.c_str() + colon + 1);
}

// ── 常驻会话（OCR / 翻译逻辑全部收敛到 core/session.cpp）──
// OcrSession 内部 mtx_ 已保证线程安全，外层无需再加锁（避免锁顺序死锁）。
ocr_qf::OcrSession g_session;
ocr_qf::AppConfig g_cfg;

// ── 请求解析 ──
struct HttpRequest {
    std::string method;
    std::string path;
    std::string body;
};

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
    req.path = line.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string headers = head.substr(lineEnd + 2);
    long len = contentLength(headers);
    if (len > 0) {
        if (static_cast<long>(body.size()) < len) return false;  // body 未收全
        req.body = body.substr(0, len);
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

std::string doOcr(const std::string& body, bool withTranslate) {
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
    }
    return ocr_qf::toJson(r);
}

std::string doTranslate(const std::string& body) {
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
bool recvAll(SOCKET s, std::vector<unsigned char>& out, size_t maxLen, int timeoutMs) {
    // 设置接收超时
    DWORD to = static_cast<DWORD>(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));

    char buf[8192];
    // 先读到 \r\n\r\n（请求头结束），再按 Content-Length 读完 body
    size_t have = 0;
    size_t hdrEnd = std::string::npos;
    std::string head;
    while (true) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        head.append(buf, n);
        if (head.find("\r\n\r\n") != std::string::npos) {
            hdrEnd = head.find("\r\n\r\n");
            break;
        }
        if (head.size() > maxLen) break;
    }
    if (hdrEnd == std::string::npos) return false;
    // 解析 Content-Length
    std::string headOnly = head.substr(0, hdrEnd);
    long len = contentLength(headOnly);
    size_t bodyHave = head.size() - (hdrEnd + 4);
    while (bodyHave < len) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        head.append(buf, n);
        bodyHave += n;
        if (head.size() > maxLen) break;
    }
    out.assign(head.begin(), head.begin() + std::min(head.size(), static_cast<size_t>(len + hdrEnd + 4)));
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

    // ── 接受循环 ──
    std::atomic<bool> running{true};
    while (running.load()) {
        SOCKET c = accept(srv, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        std::thread([c]() {
            std::vector<unsigned char> raw;
            if (!recvAll(c, raw, 32 * 1024 * 1024, 30000)) {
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
                } else if (req.method == "OPTIONS") {
                    respBody = "{\"ok\":true}";
                } else if (req.method == "GET" && req.path == "/health") {
                    respBody = handleHealth();
                } else if (req.method == "POST" && req.path == "/ocr") {
                    respBody = doOcr(req.body, false);
                } else if (req.method == "POST" && req.path == "/ocr_translate") {
                    respBody = doOcr(req.body, true);
                } else if (req.method == "POST" && req.path == "/translate") {
                    respBody = doTranslate(req.body);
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
