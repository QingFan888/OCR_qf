// core/cli_utils.cpp
// 命令行 / 共享小工具的实现。
// 说明：本文件与 cli_utils.hpp 配合，被 CLI（cli/main.cpp）、DLL（export/）与
// 后续 HTTP 服务共用。实现均不依赖 EUI-NEO，可独立链接进任意目标。
#include "cli_utils.hpp"
#include <cctype>
#include <cstdio>

namespace ocr_qf {
namespace cli {

std::string exeDir() {
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf);
    auto p = s.find_last_of("\\/");
    return (p != std::string::npos) ? s.substr(0, p + 1) : std::string();
}

std::string resolvePath(const std::string& base, const std::string& value) {
    if (value.empty()) return value;
    if (value[0] == '/' || value[0] == '\\') return value;
    if (value.size() > 1 && value[1] == ':') return value;
    return base + value;
}

bool fileExists(const std::string& path) {
    return !path.empty() && GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool readFileBytes(const std::string& path, std::vector<unsigned char>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string s = ss.str();
    out.assign(s.begin(), s.end());
    return !out.empty();
}

bool readFileText(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !out.empty();
}

// ── 剪贴板 ──
std::vector<unsigned char> clipboardBmp() {
    if (!IsClipboardFormatAvailable(CF_DIB)) return {};
    if (!OpenClipboard(nullptr)) return {};

    HANDLE h = GetClipboardData(CF_DIB);
    if (!h) { CloseClipboard(); return {}; }

    const unsigned char* p = static_cast<const unsigned char*>(GlobalLock(h));
    if (!p) { CloseClipboard(); return {}; }
    const size_t n = GlobalSize(h);

    // CF_DIB 只有 BITMAPINFOHEADER + 像素；补 14 字节 BMP 文件头包成完整 BMP。
    std::vector<unsigned char> bmp;
    bmp.reserve(n + 14);
    const unsigned int total = static_cast<unsigned int>(n + 14);
    bmp.push_back('B'); bmp.push_back('M');
    bmp.push_back(static_cast<unsigned char>(total));
    bmp.push_back(static_cast<unsigned char>(total >> 8));
    bmp.push_back(static_cast<unsigned char>(total >> 16));
    bmp.push_back(static_cast<unsigned char>(total >> 24));
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.push_back(14); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.insert(bmp.end(), p, p + n);

    GlobalUnlock(h);
    CloseClipboard();
    return bmp;
}

std::string clipboardText() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
    if (!OpenClipboard(nullptr)) return {};

    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (!h) { CloseClipboard(); return {}; }

    const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
    if (!p) { CloseClipboard(); return {}; }
    const size_t capacity = GlobalSize(h) / sizeof(wchar_t);
    std::wstring w(p, capacity);
    GlobalUnlock(h);
    CloseClipboard();

    // CF_UNICODETEXT 以 NUL 结尾，去掉尾部 NUL。
    const size_t nul = w.find(L'\0');
    if (nul != std::wstring::npos) w.resize(nul);

    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        &utf8[0], n, nullptr, nullptr);
    return utf8;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

std::string jsonStr(const std::string& s) {
    return "\"" + jsonEscape(s) + "\"";
}

std::string jsonArr(const std::string& elements) {
    return "[" + elements + "]";
}

void print(const std::string& s) {
    // UTF-8 字节直写 stdout；MSVC 下用 fwrite 避免 locale 转换丢字符。
    const size_t n = fwrite(s.data(), 1, s.size(), stdout);
    (void)n;
}

void printJson(const std::string& json) {
    print(json + "\n");
}

std::string resolveVenvPython(const std::string& baseDir, const std::string& configured) {
    // 1. 内置轻量运行时优先（build_runtime.py 生成；主 zip 仅自带 onnx 时可能缺失）。
    const std::string bundled = baseDir + "runtime/python/Scripts/python.exe";
    if (fileExists(bundled)) return bundled;
    // 2. 尊重 config 里用户配置的 paths.venv_python（相对路径按 exe 目录解析）。
    //    不再硬编码回退机器专属绝对路径——旧值 "E:/Functional/ppocr_venv/..." 换机即失效。
    //    配置为空时返回空串，tiny 引擎 start 会自然失败（CreateProcess 找不到解释器），
    //    错误信息明确指向「需要配置 Python 解释器」，好过静默用错路径。
    return resolvePath(baseDir, configured);
}

} // namespace cli
} // namespace ocr_qf
