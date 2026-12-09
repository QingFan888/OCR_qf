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
//   POST /capture         服务器抓屏，返回 base64（2026-12-09，无头抓屏）
//   POST /ocr_capture     服务器抓屏 + 识别（2026-12-09，无头抓屏）
//   POST /api/ocr             Umi-OCR 兼容（2026-12-09，方案 3 标准化）
//   POST /v1/chat/completions OpenAI 兼容（2026-12-09，方案 3 标准化）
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
//   source         full | window | rect（/capture 与 /ocr_capture 用）
//   window         标题子串（source=window 时）
//   rect           "x,y,w,h"（source=rect 时）
//
// 兼容路由的字段（2026-12-09 新增，见 http/compat_layer.hpp）：
//   /api/ocr             base64（Umi 字段名）或 image_base64；可选 options.data.format
//   /v1/chat/completions messages[].content[].image_url.url（data URI）
//
// 响应（JSON）：
//   成功：{ ok:true, ..., original_text, blocks[], translated_text, translation_ok, ... }
//   失败：{ ok:false, error:"...", error_code: <int> }
//   /api/ocr 成功：{ code:100|101, data, time, timestamp }（Umi 契约）
//   /v1/chat/completions 成功：{ id, object, created, model, choices[], usage }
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
#include <ctime>          // std::time（兼容路由的 timestamp 字段，2026-12-09）
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config/app_config.hpp"
#include "core/session.hpp"
#include "core/cli_utils.hpp"
#include "core/pipe_utils.hpp"            // base64Encode（/capture 响应编码，2026-12-09）
#include "core/screen_grab/screen_grab.hpp"   // 无头抓屏（2026-12-09）
#include "http/http_util.hpp"   // 纯函数工具集（base64/头解析/令牌/请求解析/响应构造，T2）
#include "http/compat_layer.hpp" // 外部客户端兼容层（Umi / OpenAI，2026-12-09 方案 3）

#pragma comment(lib, "ws2_32.lib")

// HTTP 纯函数工具集（http_util.hpp）的命名空间别名，
// 避免下方路由/主循环代码里到处写 ocr_qf::http:: 前缀。
namespace hu = ocr_qf::http;
// 兼容层（compat_layer.hpp）别名：Umi / OpenAI 格式转换。
namespace cp = ocr_qf::compat;

namespace {

// ── 矩形字符串解析（2026-12-09，抓屏路由用）──
// 解析 "x,y,w,h"（四个逗号分隔整数，可带负号）。非法格式返回 false。
// 为什么不用 atoi 逐个读：atoi 对 "abc" 返回 0、对 "12abc" 返回 12，
// 都会静默产生错误坐标。这里要求四个字段都是纯整数且恰好 4 个，
// 格式错误立刻报错，不猜用户意图。
// 与 cli/main.cpp 的 parseRect 同算法（两处独立实现：CLI 与 HTTP 是不同
// 可执行目标，共享需引入新公共模块；本函数仅 30 行，重复成本低于耦合成本）。
bool parseRectString(const std::string& s, int& x, int& y, int& w, int& h) {
    int vals[4] = {};
    int field = 0;
    size_t i = 0;
    while (i <= s.size() && field < 4) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        bool neg = false;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) { neg = (s[i] == '-'); ++i; }
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
        long long v = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (s[i] - '0');
            if (v > 2147483647LL) return false;   // 溢出保护
            ++i;
        }
        vals[field++] = static_cast<int>(neg ? -v : v);
        if (field == 4) {
            if (i != s.size()) return false;   // 尾部有垃圾
            break;
        }
        if (i >= s.size() || s[i] != ',') return false;
        ++i;
    }
    if (field != 4) return false;
    x = vals[0]; y = vals[1]; w = vals[2]; h = vals[3];
    return true;
}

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
        "  POST /capture         服务器抓屏，返回 base64（JSON: source, window, rect）\n"
        "  POST /ocr_capture     服务器抓屏 + 识别（同上，另可带 engine/translate/target_lang）\n"
        "  POST /api/ocr             Umi-OCR 兼容（JSON: base64, options.data.format）\n"
        "  POST /v1/chat/completions OpenAI 兼容 vision（JSON: model, messages）\n"
        "\n"
        "兼容路由说明（2026-12-09 新增）:\n"
        "  /api/ocr  响应为 Umi 契约 {code:100|101|103, data, time(秒), timestamp(Unix秒)}。\n"
        "            StarPie「自定义 HTTP」填 http://127.0.0.1:<port>/api/ocr 即可。\n"
        "  /v1/chat/completions  响应为 OpenAI chat.completion 形态。\n"
        "            **注意**：OCR_qf 是 OCR 引擎而非视觉大模型，只返回识别纯文本；\n"
        "            客户端的 LaTeX/表格/互译等输出解析模式不受支持。\n"
        "\n"
        "抓屏字段（/capture 与 /ocr_capture）:\n"
        "  source   full | window | rect（必填；monitor 源不支持）\n"
        "  window   source=window 时的标题子串（大小写不敏感，取最顶层匹配窗口）\n"
        "  rect     source=rect 时的 \"x,y,w,h\"（屏幕坐标，越界自动钳制）\n"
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

// ── 抓屏请求解析（2026-12-09，无头抓屏）──
// 从请求体里解析 source / window / rect 三个字段，构造 grab::Request。
// 返回值：true = 解析成功（req 有效）；false = 失败（err 为给客户端的错误文案，
// code 为 HTTP 状态码）。
//
// 为什么 rect 用 "x,y,w,h" 字符串而非 JSON 数组：
// core/json_parse.hpp 的 parseFlatObject 对「对象/数组」值只返回原始 JSON 文本、
// 不做嵌套解析（见该头文件设计取舍第 20-21 行）。要支持数组得扩展解析器，
// 而逗号分隔字符串用现有 jsonField 就能取到，且与 CLI 的 --capture-rect 参数
// 格式一致（用户在 CLI 和 HTTP 之间切换时心智负担更小）。
struct CaptureParseResult {
    bool ok = false;
    ocr_qf::grab::Request req;
    std::string error;
    int httpStatus = 400;
};

CaptureParseResult parseCaptureRequest(const hu::ParsedBody& body) {
    CaptureParseResult out;

    const std::string src = hu::jsonField(body, "source");
    if (src.empty()) {
        out.error = "缺少 source 字段（full | window | rect）";
        return out;
    }

    if (src == "full") {
        out.req.source = ocr_qf::grab::Source::Full;
    } else if (src == "window") {
        const std::string title = hu::jsonField(body, "window");
        if (title.empty()) {
            out.error = "source=window 时须提供 window 字段（标题子串）";
            return out;
        }
        out.req.source = ocr_qf::grab::Source::Window;
        out.req.windowTitle = title;
    } else if (src == "rect") {
        // rect 格式："x,y,w,h"（四个逗号分隔整数），与 CLI --capture-rect 一致
        const std::string rect = hu::jsonField(body, "rect");
        if (rect.empty()) {
            out.error = "source=rect 时须提供 rect 字段（格式 \"x,y,w,h\"）";
            return out;
        }
        int x, y, w, h;
        if (!parseRectString(rect, x, y, w, h)) {
            out.error = "rect 格式非法，应为 \"x,y,w,h\"（四个整数），收到 '" + rect + "'";
            return out;
        }
        out.req.source = ocr_qf::grab::Source::Rect;
        out.req.x = x; out.req.y = y; out.req.w = w; out.req.h = h;
    } else if (src == "monitor") {
        // monitor 源在 HTTP 侧不注册（docs/decisions-capture-capability.md §9 决定 1）：
        // 多显示器语义在远程调用场景下对调用方无意义（看不到服务器有几块屏），
        // 且实现需要 EnumDisplayMonitors + DPI 处理。明确拒绝而非静默回落主屏。
        out.error = "HTTP 入口不支持 monitor 源（多显示器待后续版本）";
        out.httpStatus = 400;
        return out;
    } else {
        out.error = "未知 source '" + src + "'（支持 full | window | rect）";
        return out;
    }

    out.ok = true;
    return out;
}

// ── POST /capture：只抓屏，返回 base64 ──
// 价值：让远程客户端能「让服务器截个图给我看」，不必自己截了再传 base64。
std::string doCapture(const hu::ParsedBody& body) {
    const CaptureParseResult pr = parseCaptureRequest(body);
    if (!pr.ok) return hu::jsonError(pr.error, pr.httpStatus);

    const ocr_qf::grab::Shot shot = ocr_qf::grab::grabScreenRegion(pr.req);
    if (!shot.ok) {
        // 抓屏失败映射：目标未找到 → 404（资源不存在），其余 → 500
        const int status = (shot.error_code == ocr_qf::grab::err::kTargetNotFound) ? 404 : 500;
        return hu::jsonError("抓屏失败: " + shot.error, status);
    }

    // 响应：base64 编码的 BMP + 尺寸。字段名与 /ocr 的 image_base64 对称。
    const std::string b64 = ocr_qf::base64Encode(shot.bmp);
    std::string j = "{\"ok\":true,\"image_base64\":" + ocr_qf::cli::jsonStr(b64)
        + ",\"width\":" + std::to_string(shot.width)
        + ",\"height\":" + std::to_string(shot.height)
        + ",\"format\":\"bmp\"}";
    return j;
}

// ── POST /ocr_capture：抓屏 + 识别（+ 可选翻译）一步到位 ──
std::string doOcrCapture(const hu::ParsedBody& body, bool withTranslate) {
    const CaptureParseResult pr = parseCaptureRequest(body);
    if (!pr.ok) return hu::jsonError(pr.error, pr.httpStatus);

    const ocr_qf::grab::Shot shot = ocr_qf::grab::grabScreenRegion(pr.req);
    if (!shot.ok) {
        const int status = (shot.error_code == ocr_qf::grab::err::kTargetNotFound) ? 404 : 500;
        return hu::jsonError("抓屏失败: " + shot.error, status);
    }

    // 请求级配置：与 doOcr 同策略——本地副本承载覆盖项，不写全局基线（P0-ARCH1）
    ocr_qf::AppConfig cfg = g_cfg;

    std::string eng = hu::jsonField(body, "engine");
    if (!eng.empty()) {
        // 循环上界由 kEngineNames 推导（当前 2 项：ai/onnx），增删引擎自适应。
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

    ocr_qf::SessionResult r = g_session.recognize(shot.bmp, &cfg);
    if (!r.ok) return hu::jsonError(r.error, 500);

    // 翻译：门面内部复用常驻翻译器，失败不覆盖识别结果
    if (translate && !r.original_text.empty()) {
        ocr_qf::SessionResult t = g_session.translate(r.original_text, src, tgt, &cfg);
        r.translate_backend = t.translate_backend;
        r.translated_text = t.translated_text;
        r.translation_ok = t.translation_ok;
        r.translation_error = t.translation_error;
        r.translate_ms = t.translate_ms;
        r.total_ms += t.translate_ms;
    }
    // input 字段标注抓屏来源，便于客户端区分「抓屏识别」与「传图识别」
    r.input = "capture:" + hu::jsonField(body, "source");
    return ocr_qf::toJson(r);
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

// ══════════════ 兼容路由（2026-12-09，方案 3 标准化）══════════════
// 设计要点：兼容层只做「协议形状转换」，识别逻辑仍走 doOcr 同一条路径
//（g_session.recognize），避免两套识别实现产生行为分歧。

// 从请求体中提取图片 base64（兼容三种字段名）：
//   image_base64  本项目原生字段
//   base64        Umi-OCR 字段名（StarPie 默认发送）
//   另：/v1/chat/completions 的 data URI 在 doOpenAiChat 里单独处理
// 返回空串表示未找到。
std::string extractImageB64(const hu::ParsedBody& body) {
    std::string b64 = hu::jsonField(body, "image_base64");
    if (!b64.empty()) return b64;
    // Umi 字段名是 base64（官方手册如此；注意不是 base64_data）。
    // 宽容处理：若客户端带了 data:image/png;base64, 前缀也一并剥掉。
    b64 = hu::jsonField(body, "base64");
    if (!b64.empty()) return cp::stripDataUriPrefix(b64);
    return {};
}

// ── POST /api/ocr：Umi-OCR 兼容 ──
// 请求：{"base64":"...", "options":{"data.format":"text"|"dict"}}
// 响应：{"code":100|101|103, "data":..., "time":秒, "timestamp":Unix秒}
//
// 与原生 /ocr 的差异（务必写进文档）：
//   · 状态码用 Umi 的 code 字段（100 成功 / 101 无文本），不是 ok:true
//   · time 单位是**秒**（内部 SessionResult 是毫秒）
//   · timestamp 是 Unix 秒（内部是 ISO 字符串）
//   · 失败时 HTTP 状态行仍为 200？——不是：本路由失败时返回 Umi 契约的
//     code!=100 响应体，HTTP 状态行用 200（Umi 本身就这么做，客户端按
//     code 判断）。但缺字段这类**协议错误**仍回 400，与原生路由一致。
std::string doUmiOcr(const hu::ParsedBody& body) {
    const double startTs = static_cast<double>(std::time(nullptr));

    std::string b64 = extractImageB64(body);
    if (b64.empty()) {
        // 缺字段属于协议错误：回 400 + Umi 风格错误体（客户端两种都能认）。
        return hu::jsonError("缺少 base64 或 image_base64 字段", 400);
    }
    std::vector<unsigned char> img = hu::base64Decode(b64);
    if (img.empty()) {
        return hu::jsonError("base64 解码失败或为空", 400);
    }

    // 输出格式：options.data.format，缺省 text（Umi 默认是 dict，
    // 但 text 对 StarPie 更友好且是其兼容形态之一，故缺省取 text）。
    std::string format = "text";
    // options 是嵌套对象：parseBody 的扁平解析会把它当作「值」返回原始
    // JSON 文本（形如 {"data.format":"dict"}）。这里直接对该文本再做一次
    // 扁平解析取 data.format——注意 optionsRaw 本身已是 {...}，
    // 不能再包一层花括号（旧写法 "{" + optionsRaw + "}" 会得到 {{...}}
    // 导致解析失败、format 永远回落 text，2026-12-09 实测发现）。
    const std::string optionsRaw = hu::jsonField(body, "options");
    if (!optionsRaw.empty() && optionsRaw.front() == '{') {
        const std::string fmt = hu::jsonField(hu::parseBody(optionsRaw), "data.format");
        if (!fmt.empty()) format = fmt;
    }
    if (format != "text" && format != "dict") format = "text";

    // 识别：走与 /ocr 相同的会话路径（请求级配置副本，不写全局基线）。
    ocr_qf::AppConfig cfg = g_cfg;
    ocr_qf::SessionResult r = g_session.recognize(img, &cfg);
    if (!r.ok) {
        // 引擎失败：Umi 契约用 code!=100，data 为错误原因。
        return cp::sessionToUmiJson(false, {}, {}, r.total_ms, startTs, r.error, format);
    }
    return cp::sessionToUmiJson(true, r.original_text, ocr_qf::blocksToJson(r.blocks),
                                r.total_ms, startTs, {}, format);
}

// ── POST /v1/chat/completions：OpenAI 兼容（vision 风格）──
// 请求：{"model":"...","messages":[{"role":"user","content":[
//        {"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}]}]}
// 响应：{"id","object":"chat.completion","created","model",
//        "choices":[{"index":0,"message":{"role":"assistant","content"},"finish_reason":"stop"}],
//        "usage":{...}}
//
// **能力边界（必须告知用户）**：OCR_qf 是 OCR 引擎，不是视觉大模型。
// 本端点只返回识别出的纯文本；客户端若选择 LaTeX / Markdown 表格 /
// 互译等「输出解析模式」，得到的是 OCR 原文。响应里附 ocr_engine:true
// 扩展字段供客户端识别这一点。
std::string doOpenAiChat(const std::string& rawBody) {
    const long long created = static_cast<long long>(std::time(nullptr));
    const std::string model = cp::extractOpenAiModel(rawBody);

    // 提取图片：OpenAI 的 messages 是嵌套数组，compat 层专门处理。
    std::string b64 = cp::extractOpenAiImageBase64(rawBody);
    if (b64.empty()) {
        // OpenAI 错误规范：error 对象 + 合适的 type。
        return cp::toOpenAiErrorJson(
            "messages 中未找到 image_url 图片数据（OCR_qf 仅支持图片输入）",
            "invalid_request_error", "missing_image");
    }
    std::vector<unsigned char> img = hu::base64Decode(b64);
    if (img.empty()) {
        return cp::toOpenAiErrorJson("image_url 的 base64 解码失败或为空",
                                     "invalid_request_error", "invalid_image");
    }

    ocr_qf::AppConfig cfg = g_cfg;
    ocr_qf::SessionResult r = g_session.recognize(img, &cfg);
    if (!r.ok) {
        return cp::toOpenAiErrorJson(
            r.error.empty() ? std::string("识别失败") : r.error,
            "server_error", "ocr_failed");
    }
    // 无文本：返回空 content（OpenAI 允许空回复），而非报错——
    // 「图里没字」不是错误，模型也会回空串。
    return cp::toOpenAiJson(cp::makeChatCmplId(), model, created,
                            r.original_text, r.total_ms);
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
                } else if (req.method == "POST" && req.path == "/capture") {
                    // 无头抓屏（2026-12-09）：只抓屏返回 base64，不识别
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doCapture(pb);
                } else if (req.method == "POST" && req.path == "/ocr_capture") {
                    // 无头抓屏 + 识别（2026-12-09）：一步到位
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doOcrCapture(pb, false);
                } else if (req.method == "POST" && req.path == "/translate") {
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doTranslate(pb);
                } else if (req.method == "POST" && req.path == "/api/ocr") {
                    // Umi-OCR 兼容路由（2026-12-09）：StarPie 等工具填本 URL 即可直连。
                    // 响应体是 Umi 契约（code/data/time/timestamp），不含 "ok":false
                    // 模式，故 statusLineFor 不会改写状态行——引擎失败时 HTTP 仍是
                    // 200 + code!=100，与 Umi 行为一致（客户端按 code 判断）。
                    const hu::ParsedBody pb = hu::parseBody(req.body);
                    if (!pb.ok) { status = "400 Bad Request"; respBody = hu::jsonError("请求体不是合法 JSON: " + pb.error, 400); }
                    else respBody = doUmiOcr(pb);
                } else if (req.method == "POST" && req.path == "/v1/chat/completions") {
                    // OpenAI 兼容路由（2026-12-09）：messages 是嵌套数组，
                    // 故不走 parseBody 的扁平解析，直接把原始 body 交给 compat 层。
                    // 错误体用 OpenAI 的 {"error":{...}} 形态，不含 "ok":false，
                    // 状态行需在此显式设置（下方 statusLineFor 不认 OpenAI 错误体）。
                    respBody = doOpenAiChat(req.body);
                    if (respBody.find("\"type\":\"invalid_request_error\"") != std::string::npos)
                        status = "400 Bad Request";
                    else if (respBody.find("\"type\":\"server_error\"") != std::string::npos)
                        status = "500 Internal Server Error";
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
