// engines/ai/ai_engine.cpp
// AI OCR 引擎：OpenAI 兼容 vision 接口（支持 OpenAI/豆包/Kimi/智谱/Ollama）
#include "ai_engine.hpp"
#include "../../core/pipe_utils.hpp"
#include "../../core/json_extract.hpp"
#include "../../core/url_utils.hpp"
#include <windows.h>
#include <winhttp.h>
#include <chrono>
#include <sstream>
#include <cstdlib>
#include <cctype>   // std::isspace / std::toupper（哨兵判定用，2026-12-10 方案 A）
#include <algorithm> // std::find_if / std::transform（trim + 大写化）

#pragma comment(lib, "winhttp.lib")

namespace ocr_qf {
namespace {

// 注：base64Encode / appendUtf8 / utf8ToWide 已收敛到 core/pipe_utils
//（P2-MAINT1）；JSON 字符串提取已收敛到 core/json_extract（M1，2026-12-08）
//——本文件只保留 AI 协议特有的 URL 解析。

struct Url { std::wstring host, path; INTERNET_PORT port; bool https; };

// WinHTTP 失败诊断：把 GetLastError() 的 ERROR_WINHTTP_* 码附到错误消息里。
// 动机（2026-12-08 评估）：旧实现只回「HTTP 请求失败」，DNS 解析失败、
// TLS 证书被拒、连接被重置、超时在用户看来完全一样，无法自助排错。
// 错误码是 WinHTTP 官方语义（winhttp.h 的 ERROR_WINHTTP_* 段），
// 用户拿它一比就能定位，比笼统文案有用得多。
// 注：不改控制流，只在错误消息尾部追加，故对既有行为零影响。
std::string winHttpErr(const char* stage) {
    return std::string(stage) + "（WinHTTP 错误码 "
         + std::to_string(GetLastError()) + "）";
}

// 端口解析收敛到 core/url_utils（C5，2026-12-08）：旧实现 atoi 后直接
// static_cast<INTERNET_PORT>（unsigned short），端口越界时静默截断
// （如 99999 → 34463 连到错误地址）。urlPort 严格校验 1~65535，
// 非法回落默认端口（http=80 / https=443）。
Url parseUrl(const std::string& url) {
    Url u{ L"", L"/", 80, true };
    const url::UrlHead h = url::splitUrl(url);
    u.https = h.https;
    u.path = utf8ToWide(h.path);
    u.host = utf8ToWide(h.host);
    const int p = url::urlPort(url);
    u.port = (p > 0) ? static_cast<INTERNET_PORT>(p)
                     : static_cast<INTERNET_PORT>(u.https ? INTERNET_DEFAULT_HTTPS_PORT
                                                          : INTERNET_DEFAULT_HTTP_PORT);
    return u;
}

} // namespace

bool AIEngine::start(const AppConfig& cfg) { cfg_ = cfg; return true; }
void AIEngine::stop() {}
std::string AIEngine::name() const { return "ai"; }

OcrResult AIEngine::recognize(const std::vector<unsigned char>& pngBytes) {
    OcrResult r;
    if (cfg_.ai_api_url.empty()) { r.error = "AI API 地址未配置"; return r; }
    std::string b64 = base64Encode(pngBytes);
    // OpenAI 兼容 vision 请求体
    //
    // ⚠ 2026-12-10（方案 A）：system prompt 必须带「无文字则输出 NULL」哨兵指令。
    // 动机：reasoning 模型（实测本地部署的推理型视觉模型）在无文字图上
    // 不会输出空串，而是**描述图片**——实测旧 prompt 5/5 全部返回
    // 「There is no text to recognize in this image.」「（无文字）」「No text」
    // 这类元叙述，被引擎当 OCR 文本原样上屏（confidence 恒 0，挡不住）。
    // 试过两条更"聪明"的路，都不可靠：
    //   ① 只加「无文字则输出空字符串」→ 5 轮 5 种花样（'⚗' / 'null' /
    //      '```{}```' / 'Empty.' / 'Empty string'），模型根本不守指令；
    //   ② 引擎侧做元叙述启发式过滤（正则/元词占比）→ 29 样本反复误判，
    //      'I need to buy milk'、'TEXT'、'No text on the label...' 全被误杀。
    // 哨兵值方案实测 8/8 全对：泄漏图 5/5 输出 'NULL'，有字图 3/3 正确识别。
    // 关键在「输出 exactly: NULL」——给模型一个**精确可判定**的目标，
    // 比「输出空字符串」这种模糊指令可靠得多（实测模型对精确哨兵的遵守度
    // 远高于对「留空」的遵守度）。
    // 引擎侧只认精确匹配（见下方 isNullSentinel），不做模糊匹配：
    // 真实 OCR 文本不可能整段恰好是 'NULL'，误杀风险为零。
    std::string body = "{\"model\":\"" + cfg_.ai_model
        + "\",\"messages\":[{\"role\":\"system\",\"content\":\"You are an OCR engine. "
          "Output only the recognized text from the image, exactly as it appears. "
          "Do not explain, do not describe the image, do not add commentary. "
          "If the image contains no readable text, output exactly: NULL\"},"
          // 2026-12-10：user content 去掉 text part（原 \"Recognize text:\"）。
          // 实测 PaddleOCR-VL 这种专用 OCR 模型遇到「text + image_url」混合
          // content 会陷入重复循环（把首行刷到 max_tokens 耗尽，finish=length）；
          // 仅保留 image_url 后 3/3 轮稳定且正确。任务说明已在 system prompt
          // 里完整给出，text part 本就冗余；recognizeRegions 的 text part 带
          // 编号规则、实测无此问题，故不动。
          "{\"role\":\"user\",\"content\":["
          "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,"
        + b64 + "\"}}]}],\"max_tokens\":2000}";
    Url u = parseUrl(cfg_.ai_api_url);
    HINTERNET hOpen = WinHttpOpen(L"OCR_qf/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hOpen) { r.error = winHttpErr("WinHttpOpen 失败"); return r; }
    HINTERNET hConn = WinHttpConnect(hOpen, u.host.c_str(), u.port, 0);
    if (!hConn) { WinHttpCloseHandle(hOpen); r.error = winHttpErr("WinHttpConnect 失败"); return r; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", u.path.c_str(), nullptr,
                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                    u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) {
        WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        r.error = winHttpErr("WinHttpOpenRequest 失败"); return r;
    }
    WinHttpSetTimeouts(hReq, 60000, 60000, 60000, 60000);
    // P0-SEC1：默认严格校验 TLS 证书（请求携带 Bearer api_key，
    // 旧代码无条件忽略证书错误可被中间人截获）。仅当用户显式配置
    // security.allow_invalid_cert=1（企业代理/自签场景）且目标是 HTTPS
    // 时才放宽。
    if (cfg_.allow_invalid_cert && u.https) {
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                      SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
        WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }
    std::string headers = "Content-Type: application/json\r\n";
    if (!cfg_.ai_api_key.empty()) headers += "Authorization: Bearer " + cfg_.ai_api_key + "\r\n";
    std::wstring wh = utf8ToWide(headers);
    DWORD bodyLen = static_cast<DWORD>(body.size());
    BOOL sent = WinHttpSendRequest(hReq, wh.c_str(), static_cast<DWORD>(wh.size()),
                    const_cast<char*>(body.data()), bodyLen, bodyLen, 0);
    if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        r.error = winHttpErr("HTTP 请求失败"); return r;
    }
    std::string resp;
    char buf[8192]; DWORD n = 0;
    while (WinHttpReadData(hReq, buf, sizeof(buf), &n) && n > 0) resp.append(buf, n);
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
    std::string text = jsonExtractString(resp, "content");
    // ⚠ 2026-12-10（方案 A）：哨兵判定。模型按 system prompt 约定，在无文字时
    // 输出精确的 'NULL'。这里只做**精确匹配**（去首尾空白后全等），不做
    // contains / 正则——真实 OCR 文本不可能整段恰好是 'NULL'，零误杀。
    // 大小写不敏感：实测模型稳定输出大写 'NULL'，但不同服务商/模型可能
    // 输出 'null' / 'Null'，一并认掉成本极低。
    {
        std::string trimmed = text;
        const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        trimmed.erase(trimmed.begin(),
                      std::find_if(trimmed.begin(), trimmed.end(), notSpace));
        trimmed.erase(std::find_if(trimmed.rbegin(), trimmed.rend(), notSpace).base(),
                      trimmed.end());
        std::string upper = trimmed;
        std::transform(upper.begin(), upper.end(), upper.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (upper == "NULL") {
            // 无文字不是错误：返回 ok=true + 空文本，让下游按「识别成功但无内容」
            // 处理（与 onnx 引擎检不出任何 block 的语义一致）。若报错会让用户
            // 以为识别失败，而实际上模型已经正确判断「这图没字」。
            r.ok = true;
            r.blocks.clear();
            return r;
        }
    }
    if (text.empty()) {
        // content 为空有两种成因，分开报错便于排错：
        // ① finish_reason=length：max_tokens 被 reasoning 思维链吃光
        //    （实测 max_tokens=20 时 content=0 / reasoning=101 / finish=length）。
        //    引擎硬编码 2000 通常够用，但若用户改小就会撞上。
        // ② 其他：服务端异常或模型拒答。
        const bool truncated = resp.find("\"finish_reason\":\"length\"") != std::string::npos;
        r.error = truncated
            ? "AI 响应被截断（max_tokens 不足，思维链耗尽预算）"
            : "AI 响应无 content";
        return r;
    }
    OcrBlock b;
    b.text = text;
    // P1-4：OpenAI 兼容 vision 接口不返回数值置信度。旧实现硬编码
    // confidence=1.0，导致下游「低置信度警示」永远不触发（0.75 阈值
    // 形同虚设）。改为 0.0 表示「无置信度」，由 session 层按
    // has_confidence=false 处理（与剪贴板纯文本输入语义一致）。
    b.confidence = 0.0;
    r.blocks.push_back(b);
    r.ok = true;
    return r;
}

// ════════════════ 低置信块按块复核（2026-12-10 新增）════════════════
// 供 GUI 编排层（ui_flow_work.cpp）调用：onnx 主识别 + refine 后仍低的
// 块裁成小图，一次性交给 AI 视觉模型重读。
//
// 为什么不用 recognize 逐块调：一次网络请求带 N 张图只花一次往返；
// 逐块调 N 次则延迟 ×N 且每块都要重新建立 TLS 连接。
//
// 编号协议：请求里把每张图标为「图 1」「图 2」...，system prompt 要求
// 模型每图输出一行「编号. 文本」。解析按行首编号匹配（容忍行内其他
// 空白）；缺行视为空串（模型认为该图无文字）。不用 NULL 哨兵——那是
// 整图单文本场景的约定，多图的「无文字」直接用空行表达更自然。
bool AIEngine::recognizeRegions(const std::vector<std::vector<unsigned char>>& pngList,
                                std::vector<std::string>& outTexts,
                                std::string& error,
                                RegionStats* stats) {
    outTexts.clear();
    if (stats) *stats = RegionStats{};   // 回填归零（失败路径也有确定语义）
    if (cfg_.ai_api_url.empty()) { error = "AI API 地址未配置"; return false; }
    if (pngList.empty()) { error = "无待复核图片"; return false; }

    // ── 组请求体：system + user（文字说明 + N 张编号图片）──
    std::string body = "{\"model\":\"" + cfg_.ai_model
        + "\",\"messages\":[{\"role\":\"system\",\"content\":\"You are an OCR engine. "
          "The user will send several images, each labeled with a number (Image 1, Image 2, ...). "
          "For each image, output one line in the exact format: <number>. <recognized text> "
          "Example: 1. Hello world\\n2. 你好世界\\n"
          "Output only the recognized text of each image, exactly as it appears. "
          "Do not explain, do not describe the images, do not add commentary. "
          "If an image contains no readable text, output its number with empty text.\"},"
          "{\"role\":\"user\",\"content\":[";
    // 文字说明在前（告诉模型图片编号规则），图片按编号顺序跟在后面
    body += "{\"type\":\"text\",\"text\":\"These are " + std::to_string(pngList.size())
          + " cropped text regions. Recognize each one:\"}";
    for (size_t i = 0; i < pngList.size(); ++i) {
        body += ",{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,"
              + base64Encode(pngList[i]) + "\"}}";
    }
    body += "]}],\"max_tokens\":2000}";

    // ── HTTP 请求（与 recognize 同构：WinHTTP + 60s 超时 + TLS 策略）──
    Url u = parseUrl(cfg_.ai_api_url);
    HINTERNET hOpen = WinHttpOpen(L"OCR_qf/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hOpen) { error = winHttpErr("WinHttpOpen 失败"); return false; }
    HINTERNET hConn = WinHttpConnect(hOpen, u.host.c_str(), u.port, 0);
    if (!hConn) { WinHttpCloseHandle(hOpen); error = winHttpErr("WinHttpConnect 失败"); return false; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", u.path.c_str(), nullptr,
                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                    u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) {
        WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        error = winHttpErr("WinHttpOpenRequest 失败"); return false;
    }
    WinHttpSetTimeouts(hReq, 60000, 60000, 60000, 60000);
    if (cfg_.allow_invalid_cert && u.https) {
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                      SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
        WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }
    std::string headers = "Content-Type: application/json\r\n";
    if (!cfg_.ai_api_key.empty()) headers += "Authorization: Bearer " + cfg_.ai_api_key + "\r\n";
    std::wstring wh = utf8ToWide(headers);
    DWORD bodyLen = static_cast<DWORD>(body.size());
    // ── HTTP 往返计时（2026-12-10 L3）──
    // 起点：请求体就绪、发送前；终点：响应读完。覆盖 连接+发送+服务端
    // 推理+接收 全段——性能卡「详细指标」据此区分「网络慢」与「模型推理慢」
    //（与裁块/解析两段分开）。失败路径同样回填：bodyBytes 始终有值（请求体
    // 已组好），httpMs 为失败前已耗时段。
    if (stats) stats->bodyBytes = static_cast<double>(body.size());
    const auto tHttp = std::chrono::steady_clock::now();
    BOOL sent = WinHttpSendRequest(hReq, wh.c_str(), static_cast<DWORD>(wh.size()),
                    const_cast<char*>(body.data()), bodyLen, bodyLen, 0);
    if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
        if (stats) stats->httpMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tHttp).count();
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        error = winHttpErr("HTTP 请求失败"); return false;
    }
    std::string resp;
    char buf[8192]; DWORD n = 0;
    while (WinHttpReadData(hReq, buf, sizeof(buf), &n) && n > 0) resp.append(buf, n);
    if (stats) stats->httpMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tHttp).count();
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);

    std::string text = jsonExtractString(resp, "content");
    if (text.empty()) {
        // 与 recognize 同口径区分截断/空响应
        const bool truncated = resp.find("\"finish_reason\":\"length\"") != std::string::npos;
        error = truncated ? "AI 响应被截断（max_tokens 不足，思维链耗尽预算）"
                          : "AI 响应无 content";
        return false;
    }

    // ── 解析「编号. 文本」行 ──
    // 规则：按行扫描；行首（允许前导空白）是数字 + 点/顿号 + 空白 →
    // 该编号的文本 = 剩余部分（去首尾空白）。其余行忽略（模型可能输出
    // 引导语）。缺行 → 空串。编号超出范围的行忽略。
    outTexts.assign(pngList.size(), std::string());
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        // 去前导空白
        size_t p = line.find_first_not_of(" \t\r");
        if (p == std::string::npos) continue;
        // 行首必须是数字
        if (!std::isdigit(static_cast<unsigned char>(line[p]))) continue;
        size_t q = p;
        while (q < line.size() && std::isdigit(static_cast<unsigned char>(line[q]))) ++q;
        // 数字后必须紧跟 . 或 、或 ：（容忍中文标点）
        if (q >= line.size()) continue;
        char sep = line[q];
        if (sep != '.' && sep != '、' && sep != '：' && sep != ':') continue;
        int num = 0;
        try { num = std::stoi(line.substr(p, q - p)); } catch (...) { continue; }
        if (num < 1 || num > static_cast<int>(pngList.size())) continue;
        // 文本 = 分隔符之后，去首尾空白
        std::string t = line.substr(q + 1);
        const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        t.erase(t.begin(), std::find_if(t.begin(), t.end(), notSpace));
        t.erase(std::find_if(t.rbegin(), t.rend(), notSpace).base(), t.end());
        outTexts[num - 1] = t;
    }
    return true;
}

} // namespace ocr_qf