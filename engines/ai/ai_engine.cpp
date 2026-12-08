// engines/ai/ai_engine.cpp
// AI OCR 引擎：OpenAI 兼容 vision 接口（支持 OpenAI/豆包/Kimi/智谱/Ollama）
#include "ai_engine.hpp"
#include "../../core/pipe_utils.hpp"
#include "../../core/json_extract.hpp"
#include "../../core/url_utils.hpp"
#include <windows.h>
#include <winhttp.h>
#include <sstream>
#include <cstdlib>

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
    std::string body = "{\"model\":\"" + cfg_.ai_model
        + "\",\"messages\":[{\"role\":\"system\",\"content\":\"You are an OCR engine. "
          "Output only the recognized text, no explanation.\"},"
          "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"Recognize text:\"},"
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
    if (text.empty()) { r.error = "AI 响应无 content"; return r; }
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

} // namespace ocr_qf