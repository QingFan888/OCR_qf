// engines/tiny/tiny_engine.cpp
// PP-OCRv6_tiny 引擎实现：stdin/stdout 逐行 JSON 协议
#include "tiny_engine.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace ocr_qf {
namespace {

std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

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

std::string jsonStr(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\":";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    while (p < json.size() && json[p] == ' ') ++p;
    if (p >= json.size() || json[p] != '"') return "";
    ++p;
    std::string out;
    while (p < json.size()) {
        char c = json[p];
        if (c == '"') break;
        if (c == '\\' && p + 1 < json.size()) {
            char n = json[p + 1];
            if (n == 'u' && p + 5 < json.size()) {
                unsigned int cp = static_cast<unsigned int>(
                    std::strtoul(json.substr(p + 2, 4).c_str(), nullptr, 16));
                appendUtf8(out, cp);
                p += 6; continue;
            }
            out += (n == 'n' ? '\n' : n == 't' ? '\t' : n == 'r' ? '\r' : n);
            p += 2; continue;
        }
        out += c; ++p;
    }
    return out;
}

int jsonCode(const std::string& json) {
    size_t p = json.find("\"code\":");
    if (p == std::string::npos) return -1;
    p += 7;
    while (p < json.size() && json[p] == ' ') ++p;
    int v = 0; bool any = false;
    while (p < json.size() && std::isdigit(static_cast<unsigned char>(json[p]))) {
        v = v * 10 + (json[p] - '0'); ++p; any = true;
    }
    return any ? v : -1;
}

std::string jsonArray(const std::string& json) {
    size_t p = json.find("\"data\":");
    if (p == std::string::npos) return "";
    p += 7;
    while (p < json.size() && json[p] != '[') ++p;
    if (p >= json.size()) return "";
    size_t st = p; int depth = 0;
    for (; p < json.size(); ++p) {
        if (json[p] == '[') ++depth;
        else if (json[p] == ']') { --depth; if (!depth) { ++p; break; } }
    }
    return json.substr(st, p - st);
}

std::vector<OcrBlock> parseBlocks(const std::string& arr) {
    std::vector<OcrBlock> blocks;
    size_t p = 0;
    while ((p = arr.find('{', p)) != std::string::npos) {
        size_t e = arr.find('}', p);
        if (e == std::string::npos) break;
        std::string obj = arr.substr(p, e - p + 1);
        OcrBlock b;
        b.text = jsonStr(obj, "text");
        size_t sp = obj.find("\"score\":");
        if (sp != std::string::npos) b.confidence = std::atof(obj.c_str() + sp + 8);
        size_t bp = obj.find("\"box\":");
        if (bp != std::string::npos) {
            int mnX = 1e9, mnY = 1e9, mxX = -1e9, mxY = -1e9;
            size_t q = bp;
            while ((q = obj.find('[', q)) != std::string::npos && q + 1 < obj.size()) {
                if (obj[q + 1] == '[') {
                    size_t comma = obj.find(',', q);
                    size_t end = obj.find(']', comma);
                    if (comma != std::string::npos && end != std::string::npos) {
                        int x = std::atoi(obj.substr(q + 2, comma - q - 2).c_str());
                        int y = std::atoi(obj.substr(comma + 1, end - comma - 1).c_str());
                        mnX = std::min(mnX, x); mnY = std::min(mnY, y);
                        mxX = std::max(mxX, x); mxY = std::max(mxY, y);
                    }
                }
                ++q;
            }
            if (mnX != 1e9) { b.x = mnX; b.y = mnY; b.w = mxX - mnX; b.h = mxY - mnY; }
        }
        blocks.push_back(b);
        p = e + 1;
    }
    return blocks;
}

} // namespace

std::string TinyEngine::base64Encode(const std::vector<unsigned char>& data) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        unsigned int v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += tbl[(v >> 18) & 63]; out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];  out += tbl[v & 63];
    }
    if (i < data.size()) {
        unsigned int v = data[i] << 16;
        if (i + 1 < data.size()) v |= data[i + 1] << 8;
        out += tbl[(v >> 18) & 63]; out += tbl[(v >> 12) & 63];
        out += (i + 1 < data.size()) ? tbl[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

TinyEngine::~TinyEngine() { stop(); }

bool TinyEngine::sendLine(const std::string& line) {
    if (!running_ || !hStdIn_) return false;
    std::string data = line + "\n";
    DWORD written = 0;
    return WriteFile(hStdIn_, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0;
}

std::string TinyEngine::readLine() {
    std::string out;
    char c; DWORD n = 0;
    while (hStdOut_ && ReadFile(hStdOut_, &c, 1, &n, nullptr) && n > 0) {
        if (c == '\n') break;
        out += c;
    }
    return out;
}

bool TinyEngine::start(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (running_) return true;
    std::wstring cmd = L"\"" + toWide(cfg.venv_python) + L"\" \"" + toWide(cfg.tiny_worker) + L"\"";
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE rin = nullptr, win = nullptr, rout = nullptr, wout = nullptr;
    if (!CreatePipe(&rin, &win, &sa, 0)) return false;
    if (!CreatePipe(&rout, &wout, &sa, 0)) { CloseHandle(rin); CloseHandle(win); return false; }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = rin; si.hStdOutput = wout;
    si.hStdError = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mc(cmd.begin(), cmd.end()); mc.push_back(L'\0');
    if (!CreateProcessW(nullptr, mc.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rin); CloseHandle(win); CloseHandle(rout); CloseHandle(wout);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return false;
    }
    hStdIn_ = win; hStdOut_ = rout; hProcess_ = pi.hProcess;
    CloseHandle(pi.hThread); CloseHandle(rin); CloseHandle(wout);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    running_ = true;
    // 内置轻量运行时为 CPU 版 PaddlePaddle（无 CUDA），固定走 CPU。
    // 如需 GPU 加速，把 config.ini 的 venv_python 指向外部 GPU venv 即可。
    if (!sendLine("{\"cmd\":\"init\",\"config\":{\"device\":\"cpu\"}}")) { stop(); return false; }
    if (jsonCode(readLine()) != 100) { stop(); return false; }
    return true;
}

OcrResult TinyEngine::recognize(const std::vector<unsigned char>& pngBytes) {
    std::lock_guard<std::mutex> lk(mtx_);
    OcrResult r;
    if (!running_) { r.error = "tiny 引擎未启动"; return r; }
    std::string b64 = base64Encode(pngBytes);
    if (!sendLine("{\"cmd\":\"ocr\",\"type\":\"base64\",\"data\":\"" + b64 + "\"}")) {
        r.error = "写入 worker 失败"; return r;
    }
    std::string resp = readLine();
    int code = jsonCode(resp);
    if (code == 101) { r.ok = true; return r; }
    if (code != 100) { r.error = "worker 返回码 " + std::to_string(code); return r; }
    r.blocks = parseBlocks(jsonArray(resp));
    // worker 输出顺序不保证阅读顺序，按行聚类重排
    r.sortInReadingOrder();
    r.ok = true;
    return r;
}

void TinyEngine::stop() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!running_) return;
    running_ = false;
    if (hStdIn_) { sendLine("{\"cmd\":\"exit\"}"); CloseHandle(hStdIn_); hStdIn_ = nullptr; }
    if (hStdOut_) { CloseHandle(hStdOut_); hStdOut_ = nullptr; }
    if (hProcess_) {
        if (WaitForSingleObject(hProcess_, 3000) == WAIT_TIMEOUT) TerminateProcess(hProcess_, 1);
        CloseHandle(hProcess_); hProcess_ = nullptr;
    }
}

} // namespace ocr_qf
