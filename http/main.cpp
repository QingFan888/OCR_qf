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
//   engine         ai | onnx（默认读 config.ini）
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
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config/app_config.hpp"
#include "core/session.hpp"
#include "core/cli_utils.hpp"
#include "http/http_util.hpp"   // 纯函数工具集（base64/头解析/令牌/请求解析/响应构造，T2）

#pragma comment(lib, "ws2_32.lib")

// HTTP 纯函数工具集（http_util.hpp）的命名空间别名，
// 避免下方路由/主循环代码里到处写 ocr_qf::http:: 前缀。
namespace hu = ocr_qf::http;

namespace {

// ── 服务配置 ──
struct ServerConfig {
    int port = 8080;
    std::string bind = "127.0.0.1";  // 默认只监听回环地址
    std::string configPath;          // --config
    std::string token;               // 访问令牌（见下方 tokenSource 的优先级链）
    // 令牌来源描述，仅用于启动日志提示（不打印令牌本身）。
    // S3（2026-12-08）：新增 --token-file 与环境变量两种不暴露令牌的传参途径。
    std::string tokenSource;
};

// ── 并发上限（2026-12-08，P0-1）──
// 旧实现每连接一个 std::thread 且无上限，简单的连接洪水即可耗尽线程/内存。
// 用信号量限流：超出上限的连接立即回 503 并关闭，不排队（排队会放大占用）。
//
// 每连接一个 detach 线程的取舍（2026-12-08，P4 评估结论）：
// 线程创建开销在 16 并发上限下完全可控——单请求本身要走 ORT 推理
// （百毫秒级），线程创建（约几十微秒）占比可忽略，不值得为它引入线程池。
// detach 的语义风险（线程生命周期无人管理）在此处是安全的：
// 连接线程只捕获 socket 句柄与值语义的配置副本，不引用栈上对象，
// 且活跃计数由线程内的 Guard 在析构时归还，异常路径也会归还。
//
// ⚠ 隐式契约：本设计依赖 kMaxConcurrentConns 作为唯一的资源上界。
// 若要把上限提到数百以上（或改成无上限），必须先换线程池——
// 否则每连接一线程会重新引入旧实现被修掉的线程耗尽问题。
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
        "  --token-file <p>  从文件读令牌（内容去首尾空白）。令牌不出现在进程命令行里，\n"
        "                    推荐用此方式代替 --token（Windows 进程列表可见完整命令行）\n"
        "  --config <path>   配置文件（默认 exe 目录/config.ini）\n"
        "  --help            显示帮助\n"
        "\n"
        "认证（非回环绑定时强制）:\n"
        "  除 GET /health 与 OPTIONS 预检外，所有请求须携带令牌，二者之一：\n"
        "    请求头  X-OCR-QF-Token: <token>\n"
        "    查询串  ?token=<token>\n"
        "\n"
        "令牌传参优先级（高 → 低）:\n"
        "  1. --token-file <p>        从文件读（不暴露于命令行）\n"
        "  2. 环境变量 OCR_QF_HTTP_TOKEN\n"
        "  3. --token <t>             会出现在进程命令行中，仅临时调试用\n"
        "  4. config.ini 的 external.http.token\n";
    ocr_qf::cli::print(h);
}

// ── 常驻会话（OCR / 翻译逻辑全部收敛到 core/session.cpp）──
// OcrSession 内部 mtx_ 已保证线程安全，外层无需再加锁（避免锁顺序死锁）。
ocr_qf::OcrSession g_session;
ocr_qf::AppConfig g_cfg;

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

std::string doOcr(const hu::ParsedBody& body, bool withTranslate) {
    std::string b64 = hu::jsonField(body, "image_base64");
    if (b64.empty()) return hu::jsonError("缺少 image_base64", 400);
    std::vector<unsigned char> img = hu::base64Decode(b64);
    if (img.empty()) return hu::jsonError("image_base64 解码失败或为空", 400);

    // 请求级配置：本地副本承载本请求的覆盖项（engine/语种/翻译开关），
    // 经 recognize/translate 参数传入会话——不写全局基线配置，
    // 并发请求互不串扰（2026-12-08，P0-ARCH1）。
    ocr_qf::AppConfig cfg = g_cfg;

    std::string eng = hu::jsonField(body, "engine");
    if (!eng.empty()) {
        // 循环上界由 kEngineNames 推导（当前 2 项：ai/onnx），增删引擎自适应。
        // 历史教训：旧实现写死 k < 3，导致 "onnx" 永远匹配不上、被误报为
        // 「未知引擎」400（2026-12-08 修复）——本处必须保持 sizeof 推导。
        bool ok = false;
        constexpr int kEngineCount = static_cast<int>(sizeof(ocr_qf::kEngineNames) / sizeof(ocr_qf::kEngineNames[0]));
        for (int k = 0; k < kEngineCount; ++k)
            if (eng == ocr_qf::kEngineNames[k]) { cfg.engine = static_cast<ocr_qf::EngineType>(k); ok = true; }
        if (!ok) return hu::jsonError("未知引擎 '" + eng + "'", 400);
    }

    bool translate = withTranslate;
    std::string tr = hu::jsonField(body, "translate");
    if (!tr.empty()) translate = (tr == "true");
    std::string src = hu::jsonField(body, "source_lang");
    if (!src.empty()) cfg.source_lang = src;
    std::string tgt = hu::jsonField(body, "target_lang");
    if (!tgt.empty()) cfg.target_lang = tgt;

    ocr_qf::SessionResult r = g_session.recognize(img, &cfg);
    if (!r.ok) {
        int code = (r.error_code == 5) ? 500 : 500;
        return hu::jsonError(r.error, code);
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

std::string doTranslate(const hu::ParsedBody& body) {
    std::string text = hu::jsonField(body, "text");
    if (text.empty()) return hu::jsonError("缺少 text 字段", 400);

    ocr_qf::AppConfig cfg = g_cfg;
    std::string bk = hu::jsonField(body, "backend");
    if (!bk.empty()) {
        // 同上：用 sizeof 推导项数，避免将来增删后端时上界再次失配。
        bool ok = false;
        constexpr int kBackendCount = static_cast<int>(sizeof(ocr_qf::kBackendNames) / sizeof(ocr_qf::kBackendNames[0]));
        for (int k = 0; k < kBackendCount; ++k)
            if (bk == ocr_qf::kBackendNames[k]) { cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(k); ok = true; }
        if (!ok) return hu::jsonError("未知翻译后端 '" + bk + "'", 400);
    }
    std::string src = hu::jsonField(body, "source_lang");
    if (!src.empty()) cfg.source_lang = src;
    std::string tgt = hu::jsonField(body, "target_lang");
    if (!tgt.empty()) cfg.target_lang = tgt;

    // 请求级配置经参数传入会话，不写全局基线（P0-ARCH1）
    ocr_qf::SessionResult r = g_session.translate(text, src, tgt, &cfg);

    // 翻译失败：仍返回 502 错误响应（与原 HTTP 契约一致）
    if (!r.translation_ok) return hu::jsonError("翻译失败: " + r.error, 502);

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
    const long len = hu::contentLength(headOnly);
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
            sc.tokenSource = "命令行 --token";
        }
        else if (a == "--token-file") {
            // S3（2026-12-08）：从文件读令牌，避免令牌出现在进程命令行里。
            // Windows 下 Process Explorer / GetProcessImageFileName 都能看到
            // 完整命令行，--token 传参等于把令牌暴露给同机任何能列进程的用户。
            std::string p = need("--token-file");
            if (p.empty()) return 2;
            std::string content;
            if (!ocr_qf::cli::readFileText(p, content)) {
                ocr_qf::cli::print("错误: 无法读取令牌文件 '" + p + "'\n");
                return 2;
            }
            // 去掉首尾空白（含换行）：文件常由 echo/编辑器写入，带尾部 \n
            size_t b = content.find_first_not_of(" \t\r\n");
            size_t e = content.find_last_not_of(" \t\r\n");
            sc.token = (b == std::string::npos) ? std::string() : content.substr(b, e - b + 1);
            sc.tokenSource = "令牌文件 --token-file";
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
        // C2（2026-12-08）：配置端口非法时显式提示并回落默认 8080，
        // 不再静默吞掉（旧实现 atoi("abc")==0 → 无提示回落，用户无感知）。
        // validateConfig 已保证 loadConfig 后该字段合法，此处双保险。
        if (ocr_qf::validHttpPort(g_cfg.external_http_port)) {
            sc.port = atoi(g_cfg.external_http_port.c_str());
        } else {
            ocr_qf::cli::print(
                "警告: external.http.port 配置非法（'" + g_cfg.external_http_port +
                "'），已回落默认端口 " + std::to_string(ocr_qf::kHttpPortDefault) + "。\n"
                "      请检查 config.ini 该键：需为 1~65535 的纯数字。\n");
            sc.port = ocr_qf::kHttpPortDefault;
        }
    }
    if (!bindFromCli && !g_cfg.external_http_bind.empty()) {
        sc.bind = g_cfg.external_http_bind;
    }
    // 令牌优先级链（S3，2026-12-08）：
    //   --token-file > 环境变量 OCR_QF_HTTP_TOKEN > --token > config.ini
    // 前三种都不会把令牌写进进程命令行，故优先于 --token 与配置文件。
    // 注意：环境变量同样可被同机进程读取（OpenProcess + 读环境块），
    // 但比命令行门槛高，且不会出现在进程列表工具的显眼位置。
    if (sc.tokenSource.empty()) {
        // 用 _dupenv_s 而非 getenv：后者在 MSVC /W4 下触发 C4996 弃用警告
        //（本项目要求零警告）。_dupenv_s 分配的内存须由调用方 free，
        // 用 RAII 包装确保任何路径（含后续抛异常）都不泄漏。
        struct EnvFree { void operator()(char* p) const { std::free(p); } };
        char* envBuf = nullptr;
        size_t envLen = 0;
        std::unique_ptr<char, EnvFree> envPtr(nullptr, EnvFree());
        if (_dupenv_s(&envBuf, &envLen, "OCR_QF_HTTP_TOKEN") == 0 && envBuf) {
            envPtr.reset(envBuf);
            if (envBuf[0]) { sc.token = envBuf; sc.tokenSource = "环境变量 OCR_QF_HTTP_TOKEN"; }
        }
    }
    if (sc.tokenSource.empty() && !g_cfg.external_http_token.empty()) {
        sc.token = g_cfg.external_http_token;
        sc.tokenSource = "配置文件 external.http.token";
    }
    // 仍为空说明只可能来自 --token（解析循环已置 tokenSource）
    if (sc.tokenSource.empty() && !sc.token.empty()) sc.tokenSource = "命令行 --token";

    // ── 认证策略（2026-12-08，P0-1，fail-closed）──
    // 回环绑定：令牌可选（本机进程间调用，无网络暴露面）；
    // 非回环绑定：必须配置令牌，否则拒绝启动。理由——服务无用户体系，
    // 一旦绑到 0.0.0.0 又无令牌，局域网内任何设备都能调用 /ocr 与 /translate，
    // 后者还会携带 translate.online_api_key 走后端，等于借本机的 API 额度。
    const bool requireToken = !isLoopbackBind(sc.bind);
    if (requireToken && sc.token.empty()) {
        ocr_qf::cli::print(
            "错误: 绑定地址 " + sc.bind + " 非回环，必须配置访问令牌后启动。\n"
            "      四种传参方式（推荐前两种，不会暴露在进程命令行里）：\n"
            "        1. --token-file <path>   从文件读令牌（文件内容去首尾空白）\n"
            "        2. 环境变量 OCR_QF_HTTP_TOKEN\n"
            "        3. config.ini 的 external.http.token\n"
            "        4. --token <t>           会出现在进程命令行中，仅临时调试用\n"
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
        // 只打印来源，绝不打印令牌本身（S3）
        if (!sc.tokenSource.empty())
            ocr_qf::cli::print("令牌来源: " + sc.tokenSource + "\n");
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
            const std::string resp = hu::httpResponse("503 Service Unavailable",
                hu::jsonError("并发连接数已达上限，请稍后重试", 503));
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
            if (!recvAll(c, raw, hu::kMaxBodyBytes, 30000)) {
                closesocket(c);
                return;
            }
            hu::HttpRequest req;
            std::string respBody;
            std::string status = "200 OK";
            try {
                if (!hu::parseRequest(raw, req)) {
                    status = "400 Bad Request";
                    respBody = hu::jsonError("无法解析 HTTP 请求", 400);
                } else if (req.bodyTooLarge) {
                    status = "413 Payload Too Large";
                    respBody = hu::jsonError("请求体超过上限 16MB", 413);
                } else if (req.bodyMalformed) {
                    status = "400 Bad Request";
                    respBody = hu::jsonError("Content-Length 非法或请求体未收全", 400);
                } else if (req.method == "OPTIONS") {
                    // CORS 预检不带业务数据，无需认证
                    respBody = "{\"ok\":true}";
                } else if (requireToken && req.path != "/health"
                           && !hu::tokenOk(sc.token, req.headers, req.query)) {
                    status = "401 Unauthorized";
                    respBody = hu::jsonError("缺少或无效的访问令牌", 401);
                } else if (req.method == "GET" && req.path == "/health") {
                    respBody = handleHealth();
                } else if (req.method == "POST" && req.path == "/ocr") {
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doOcr(pb, false);
                } else if (req.method == "POST" && req.path == "/ocr_translate") {
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doOcr(pb, true);
                } else if (req.method == "POST" && req.path == "/translate") {
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doTranslate(pb);
                } else {
                    status = "404 Not Found";
                    respBody = hu::jsonError("未知路由 " + req.method + " " + req.path, 404);
                }
            } catch (const std::exception& e) {
                // 引擎子进程 / 翻译器抛出的异常不能杀死服务进程：
                // 转成 500 响应，服务继续存活。
                status = "500 Internal Server Error";
                respBody = hu::jsonError(std::string("内部错误: ") + e.what(), 500);
                ocr_qf::cli::print("请求处理异常: " + std::string(e.what()) + "\n");
            }
            // 2026-12-09 修复：业务路由（doOcr/doTranslate）的错误响应体里
            // error_code 是 400/500/502，但状态行此前恒为 "200 OK"，
            // 按状态码判断的客户端会误判成功。统一在此把错误体映射回
            // 对应状态行；成功体（含协议层已显式设码的响应）原样通过。
            std::string resp = hu::httpResponse(hu::statusLineFor(status, respBody), respBody);
            const char* p = resp.data();
            int sent = 0;
            while (sent < static_cast<int>(resp.size())) {
                int n = send(c, p + sent, static_cast<int>(resp.size() - sent), 0);
                if (n <= 0) break;
                sent += n;
            }
            closesocket(c);
            // detach：连接线程自生自灭，活跃计数由上面的 Guard 归还。
            // 成立前提是 kMaxConcurrentConns 提供了资源上界，见其定义处注释。
        }).detach();
    }

    closesocket(srv);
    WSACleanup();
    return 0;
}
