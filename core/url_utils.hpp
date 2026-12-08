// core/url_utils.hpp
// URL 拆分与端口解析（2026-12-08，C5 + M2 收敛）。
//
// 背景：ai_engine.cpp 与 translators.cpp 各有一份 parseUrl（约 15 行重复），
// 且端口解析直接 atoi 后 static_cast<INTERNET_PORT>（unsigned short）：
// 用户配置 local_http_url=http://host:99999/ 时 atoi 返回 99999，
// 截断为 34463 后连到错误地址，无任何提示（静默错误）。
//
// 本模块提供：
//   · parseUrlPort：端口字符串 → 端口值（0 = 非法/未指定），严格校验
//     1~65535；非法时由调用方回落默认端口（可选记日志）；
//   · splitUrl：scheme://host:port/path → UrlParts（host/path/https），
//     不含端口——端口单独用 parseUrlPort 解析，避免截断歧义。
//
// 设计取舍：header-only（仅 <string> 依赖，无 Win32/INTERNET_PORT），
// 各引擎文件保留自己的 UrlParts 定义（INTERNET_PORT 属 winhttp.h），
// 只复用这里的纯文本解析——避免改动 7 处 CMake 目标。
#pragma once

#include <string>

namespace ocr_qf {
namespace url {

// URL 拆分结果（不含端口；端口用 parseUrlPort 单独解析）。
struct UrlHead {
    std::string host;   // 主机名（不含端口）
    std::string path;   // 路径（含前导 '/'，缺省 "/"）
    bool https = true;  // scheme 为 https
};

// 拆分 "scheme://host:port/path" → host/path/https。
// 无 scheme 时按 http 处理（与旧实现一致）。
inline UrlHead splitUrl(const std::string& url) {
    UrlHead h;
    const size_t p = url.find("://");
    const std::string rest = (p == std::string::npos) ? url : url.substr(p + 3);
    h.https = (p != std::string::npos) && url.compare(0, 5, "https") == 0;
    const size_t slash = rest.find('/');
    const std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    h.path = (slash == std::string::npos) ? "/" : rest.substr(slash);
    const size_t colon = authority.find(':');
    h.host = (colon == std::string::npos) ? authority : authority.substr(0, colon);
    return h;
}

// 解析端口字符串（authority 中 ':' 之后的部分）。
// 返回 0 表示「未指定或非法」：
//   · 非数字、空串、含多余字符、负号、前导零、超范围（>65535 或 <1）均返回 0；
//   · 合法时返回 1~65535。
// 调用方拿到 0 时回落默认端口（http=80 / https=443），
// 并建议记一条诊断日志说明「配置端口非法，已回落默认」。
inline int parseUrlPort(const std::string& portStr) {
    if (portStr.empty()) return 0;
    // 前导零判非法：与 JSON number 语法一致（C3 同源规则）
    if (portStr.size() > 1 && portStr[0] == '0') return 0;
    long v = 0;
    for (char c : portStr) {
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
        if (v > 65535L) return 0;  // 防溢出提前退出
    }
    if (v < 1) return 0;
    return static_cast<int>(v);
}

// 从完整 URL 提取端口：在 authority 段内找 ':'（scheme 之后的 host:port 部分），
// 而非直接对整个 URL 找——避免路径里带 ':' 时误取（C5）。
// 返回 0 表示「未指定或非法」，调用方回落默认端口。
inline int urlPort(const std::string& url) {
    const size_t schemeEnd = url.find("://");
    const size_t authStart = (schemeEnd == std::string::npos) ? 0 : schemeEnd + 3;
    const size_t slash = url.find('/', authStart);
    const size_t authEnd = (slash == std::string::npos) ? url.size() : slash;
    const size_t colon = url.find(':', authStart);
    if (colon == std::string::npos || colon >= authEnd) return 0;
    return parseUrlPort(url.substr(colon + 1, authEnd - colon - 1));
}

} // namespace url
} // namespace ocr_qf