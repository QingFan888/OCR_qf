// 诊断日志：把带时间戳、线程号、进程号的关键节点追加到 exe 同目录的 OCR_qf_diagnose.log。
// 用于定位「点开始后无后续」的失败路径。
//
// P2-5（2026-12-08）改造：
//  · 开关：默认关闭（setEnabled 由配置加载后调用，读 diag.enabled）；
//    关闭时 log/logFormat 直接返回，不写盘。
//  · 上限：单文件超过 2MB 自动轮转——旧文件改名为 .log.1（覆盖旧的），
//    新日志从空文件开始，避免无限增长。
//  · 旧版「始终开启」的行为由配置 diag.enabled=1 显式恢复。
//  · B5（2026-12-15）归一：新增 dlog()（log() 别名）；engines/onnx/ort_refine.cpp
//    的 refineDiagLog 转发至此，全项目诊断日志收敛为这一份单 writer。
#pragma once

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>

#include "core/diag_switch.hpp"   // 共享开关与上限（P2-5）

namespace diag {

// 日志文件路径（exe 所在目录）。
inline std::string logPath() {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    auto pos = s.find_last_of("\\/");
    if (pos != std::string::npos) s = s.substr(0, pos + 1);
    return s + "OCR_qf_diagnose.log";
}

// ── 开关与上限（P2-5）──
// 实际状态存在 core/diag_switch.hpp（跨层共享），这里只做转发。
inline void setEnabled(bool on) { ocr_qf::setDiagEnabled(on); }
inline bool isEnabled() { return ocr_qf::isDiagEnabled(); }

// 若当前日志超过上限，轮转：OCR_qf_diagnose.log → OCR_qf_diagnose.log.1
inline void rotateIfNeeded() {
    const std::string path = logPath();
    WIN32_FILE_ATTRIBUTE_DATA fd{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fd)) return;
    const long long size = (static_cast<long long>(fd.nFileSizeHigh) << 32)
                         | static_cast<long long>(fd.nFileSizeLow);
    if (size < ocr_qf::kDiagMaxLogBytes) return;
    const std::string bak = path + ".1";
    DeleteFileA(bak.c_str());           // 旧历史直接覆盖
    // MoveFileExA 带 MOVEFILE_REPLACE_EXISTING 兜底（DeleteFile 已删，双保险）
    MoveFileExA(path.c_str(), bak.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// 追加一条带时间戳/进程/线程的日志。开关关闭时直接返回。
inline void log(const std::string& msg) {
    if (!ocr_qf::isDiagEnabled()) return;
    rotateIfNeeded();
    FILE* f = nullptr;
    if (fopen_s(&f, logPath().c_str(), "ab") != 0 || !f) return;
    char ts[32] = {};
    std::time_t now = std::time(nullptr);
    std::tm tmv = {};
    localtime_s(&tmv, &now);
    std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(f, "[%s] [pid=%lu tid=%lu] %s\n",
            ts,
            (unsigned long)GetCurrentProcessId(),
            (unsigned long)GetCurrentThreadId(),
            msg.c_str());
    fflush(f);
    fclose(f);
}

// printf 风格的追加日志（与 log() 同格式，便于在调用处直接写格式化串）。
inline void logFormat(const char* fmt, ...) {
    if (!ocr_qf::isDiagEnabled()) return;
    char buf[1024] = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    log(std::string(buf));
}

// dlog：log() 的别名（B5 归一，2026-12-15）。
// 引擎层调用点（engines/onnx/ort_refine.cpp 的 refineDiagLog）经此转发，
// 收敛到上面的单一 writer log()；纯新增、不改已有签名
// （app/screen_capture.cpp 匿名命名空间里的局部 dlog 助手不受影响）。
inline void dlog(const std::string& m) { log(m); }

} // namespace diag
