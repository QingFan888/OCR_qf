// engines/translate/translators.cpp
// 四种翻译后端实现：MyMemory / 在线 API / 本地 HTTP / llama.cpp
#include "translators.hpp"
#include <windows.h>
#include <winhttp.h>
#include <sstream>
#include <algorithm>
#include <cctype>

#pragma comment(lib, "winhttp.lib")

namespace ocr_qf {
namespace {

// ─────────── 通用工具 ───────────

// URL percent 编码
std::string urlEncode(const std::string& s) {
    std::ostringstream os;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            os << c;
        } else {
            os << '%' << std::hex << std::uppercase
               << static_cast<int>(c >> 4) << static_cast<int>(c & 0xF) << std::dec;
        }
    }
    return os.str();
}

// UTF-8 字符串转宽字符（用于 WinHTTP）
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

// \uXXXX 转义还原为 UTF-8
void appendUtf8(std::string& out, unsigned int cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// 从 JSON 中提取字符串值（支持 \uXXXX）
std::string jsonGetString(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\":";
    size_t pos = json.find(pat);
    if (pos == std::string::npos) return "";
    pos += pat.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return "";
    ++pos;
    std::string out;
    while (pos < json.size()) {
        char c = json[pos];
        if (c == '"') break;
        if (c == '\\' && pos + 1 < json.size()) {
            char n = json[pos + 1];
            if (n == 'u' && pos + 5 < json.size()) {
                unsigned int cp = static_cast<unsigned int>(
                    std::strtoul(json.substr(pos + 2, 4).c_str(), nullptr, 16));
                appendUtf8(out, cp);
                pos += 6;
                continue;
            }
            switch (n) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                default:  out += n; break;
            }
            pos += 2;
            continue;
        }
        out += c;
        ++pos;
    }
    return out;
}

// 从 JSON 中提取数字值。兼容两种形式：
//   "responseStatus": 200   （无引号数字）
//   "responseStatus": "403" （引号包裹的数字，MyMemory 异常时返回字符串）
int jsonGetNumber(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\":";
    size_t pos = json.find(pat);
    if (pos == std::string::npos) return -1;
    pos += pat.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    // 若值是字符串形式（引号包裹的数字），剥掉开引号再读
    if (pos < json.size() && json[pos] == '"') ++pos;
    int val = 0;
    bool any = false;
    while (pos < json.size() && std::isdigit(static_cast<unsigned char>(json[pos]))) {
        val = val * 10 + (json[pos] - '0');
        ++pos; any = true;
    }
    return any ? val : -1;
}

// 拆分 URL：scheme://host:port/path
struct UrlParts { std::wstring host; std::wstring path; INTERNET_PORT port; bool https; };

UrlParts parseUrl(const std::string& url) {
    UrlParts u{ L"", L"/", 80, true };
    size_t p = url.find("://");
    std::string rest = (p == std::string::npos) ? url : url.substr(p + 3);
    u.https = (p == std::string::npos) || url.compare(0, 5, "https") == 0;
    size_t slash = rest.find('/');
    std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    u.path = utf8ToWide((slash == std::string::npos) ? "/" : rest.substr(slash));
    size_t colon = authority.find(':');
    std::string host = (colon == std::string::npos) ? authority : authority.substr(0, colon);
    if (colon != std::string::npos) {
        u.port = static_cast<INTERNET_PORT>(std::atoi(authority.c_str() + colon + 1));
    } else {
        u.port = u.https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    }
    u.host = utf8ToWide(host);
    return u;
}

// HTTP 请求（GET/POST）；headers 为 null 表示无额外头
std::string httpRequest(const std::string& url, const std::string& method,
                        const std::string& body, const std::string& headers,
                        int timeoutMs = 20000) {
    UrlParts u = parseUrl(url);
    HINTERNET hOpen = WinHttpOpen(L"OCR_qf/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hOpen) return "";
    HINTERNET hConn = WinHttpConnect(hOpen, u.host.c_str(), u.port, 0);
    if (!hConn) { WinHttpCloseHandle(hOpen); return ""; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, utf8ToWide(method).c_str(),
                    u.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen); return ""; }

    WinHttpSetTimeouts(hReq, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    // 忽略证书错误（企业代理/自签场景），保证可用性
    DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                  SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                  SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));

    std::wstring wh = utf8ToWide(headers);
    LPCWSTR hdrv = headers.empty() ? nullptr : wh.c_str();
    DWORD bodyLen = body.empty() ? 0 : static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(hReq, hdrv, headers.empty() ? 0 : static_cast<DWORD>(wh.size()),
                            body.empty() ? nullptr : const_cast<char*>(body.data()),
                            bodyLen, bodyLen, 0)) {
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        return "";
    }
    if (!WinHttpReceiveResponse(hReq, nullptr)) {
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        return "";
    }
    std::string out;
    char buf[8192];
    DWORD n = 0;
    while (WinHttpReadData(hReq, buf, sizeof(buf), &n) && n > 0) {
        out.append(buf, n);
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hOpen);
    return out;
}

// OpenAI 兼容 chat/completions 调用（在线 API / 本地 HTTP 共用）
TranslateResult openAiChat(const std::string& url, const std::string& apiKey,
                           const std::string& model, const std::string& prompt,
                           const std::string& text, const std::string& tgt) {
    TranslateResult r;
    std::string sys = "You are a translator. Translate the user's text into " + tgt
                    + ". Output ONLY the translation, no explanation.";
    // 构造 JSON（text 需转义引号与反斜杠）
    std::string esc;
    for (char c : text) {
        if (c == '"' || c == '\\') esc += '\\';
        esc += c;
    }
    std::string body = "{\"model\":\"" + model
        + "\",\"messages\":[{\"role\":\"system\",\"content\":\"" + sys
        + "\"},{\"role\":\"user\",\"content\":\"" + esc + "\"}],\"temperature\":0}";
    std::string headers = "Content-Type: application/json\r\n";
    if (!apiKey.empty()) headers += "Authorization: Bearer " + apiKey + "\r\n";
    std::string resp = httpRequest(url, "POST", body, headers, 60000);
    if (resp.empty()) { r.error = "HTTP 请求失败或超时"; return r; }
    std::string content = jsonGetString(resp, "content");
    if (content.empty()) { r.error = "响应中未找到 content"; return r; }
    r.ok = true;
    r.text = content;
    return r;
}

} // namespace

// ─────────── MyMemory ───────────
bool MyMemoryTranslator::start(const AppConfig& cfg) { cfg_ = cfg; return true; }
void MyMemoryTranslator::stop() {}

TranslateResult MyMemoryTranslator::translate(const std::string& text,
                                              const std::string& src,
                                              const std::string& tgt) {
    TranslateResult r;
    // 源语言为 auto/空时，MyMemory 接受 "auto" 作为自动检测的源语言令牌
    // （空串会拼出 "langpair=|zh-CN"，被 MyMemory 判为 403 INVALID LANGUAGE PAIR）。
    std::string srcPart = (src == "auto" || src.empty()) ? "auto" : src;
    std::vector<std::string> chunks;
    for (size_t i = 0; i < text.size(); i += 500) {
        chunks.push_back(text.substr(i, 500));
    }
    std::string result;
    for (const auto& ch : chunks) {
        std::string url = "https://api.mymemory.translated.net/get?q=" + urlEncode(ch)
                        + "&langpair=" + urlEncode(srcPart) + "|" + urlEncode(tgt);
        std::string resp = httpRequest(url, "GET", "", "");
        if (resp.empty()) { r.error = "MyMemory 请求失败（网络错误或超时）"; return r; }
        int status = jsonGetNumber(resp, "responseStatus");
        if (status == 429) {
            // 免费接口按 IP 每日限流，耗尽后需等待重置（外部限制，非代码问题）
            r.error = "MyMemory 免费额度已用尽（每日限流，约 24 小时后重置）；"
                      "可改用其他翻译后端（--backend onlineapi/localhttp/llamacpp）";
            return r;
        }
        if (status == 403) {
            r.error = "MyMemory 语言对无效（INVALID LANGUAGE PAIR），请检查 source_lang/target_lang 配置";
            return r;
        }
        if (status != 200) { r.error = "MyMemory 状态异常: " + std::to_string(status); return r; }
        std::string t = jsonGetString(resp, "translatedText");
        if (t.empty()) { r.error = "MyMemory 无译文"; return r; }
        result += t;
    }
    r.ok = true;
    r.text = result;
    return r;
}

// ─────────── 在线 API ───────────
bool OnlineApiTranslator::start(const AppConfig& cfg) { cfg_ = cfg; return true; }
void OnlineApiTranslator::stop() {}

TranslateResult OnlineApiTranslator::translate(const std::string& text,
                                               const std::string&,
                                               const std::string& tgt) {
    return openAiChat(cfg_.online_api_url, cfg_.online_api_key, cfg_.ai_model,
                      "translate", text, tgt);
}

// ─────────── 本地 HTTP ───────────
bool LocalHttpTranslator::start(const AppConfig& cfg) { cfg_ = cfg; return true; }
void LocalHttpTranslator::stop() {}

TranslateResult LocalHttpTranslator::translate(const std::string& text,
                                               const std::string&,
                                               const std::string& tgt) {
    return openAiChat(cfg_.local_http_url, "", cfg_.local_http_model,
                      "translate", text, tgt);
}

// ─────────── llama.cpp ───────────
bool LlamaCppTranslator::start(const AppConfig& cfg) {
    cfg_ = cfg;
    return !cfg_.llamacpp_exe.empty() && !cfg_.llamacpp_model.empty();
}
void LlamaCppTranslator::stop() {}

TranslateResult LlamaCppTranslator::translate(const std::string& text,
                                              const std::string&,
                                              const std::string& tgt) {
    TranslateResult r;
    if (cfg_.llamacpp_exe.empty() || cfg_.llamacpp_model.empty()) {
        r.error = "llama.cpp 未配置 exe 或模型路径";
        return r;
    }
    // 用临时文件传递提示词，避免命令行长度与转义问题
    wchar_t tmpDir[MAX_PATH], tmpFile[MAX_PATH];
    GetTempPathW(MAX_PATH, tmpDir);
    GetTempFileNameW(tmpDir, L"qf", 0, tmpFile);
    std::string prompt = "Translate the following text into " + tgt
                       + ". Output ONLY the translation:\n" + text;
    HANDLE h = CreateFileW(tmpFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, prompt.data(), static_cast<DWORD>(prompt.size()), &written, nullptr);
        CloseHandle(h);
    }
    // 构造命令行：llama-cli -m <model> -f <promptfile> -no-cnv
    std::string exe = cfg_.llamacpp_exe, model = cfg_.llamacpp_model;
    std::wstring wexe(exe.begin(), exe.end()), wmodel(model.begin(), model.end());
    std::wstring cmd = L"\"" + wexe + L"\" -m \"" + wmodel + L"\" -f \"" + tmpFile
                     + L"\" -no-cnv --silent";
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        DeleteFileW(tmpFile);
        r.error = "创建管道失败";
        return r;
    }
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite; si.hStdError = hWrite;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead); DeleteFileW(tmpFile);
        r.error = "启动 llama-cli 失败";
        return r;
    }
    // 读全部输出
    std::string out;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(hRead, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
    WaitForSingleObject(pi.hProcess, 120000);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(hRead);
    DeleteFileW(tmpFile);
    // 取最后一个非空行作为译文
    std::string last;
    std::istringstream iss(out);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty()) last = line;
    }
    if (last.empty()) { r.error = "llama.cpp 无输出"; return r; }
    r.ok = true;
    r.text = last;
    return r;
}

} // namespace ocr_qf
