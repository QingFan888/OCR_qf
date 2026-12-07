// 诊断日志：把带时间戳、线程号、进程号的关键节点追加到 exe 同目录的 OCR_qf_diagnose.log。
// 用于定位「点开始后无后续」的失败路径。始终开启，不影响正式版行为（只追加文件）。
#pragma once

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>

namespace diag {

// 定位日志文件路径（exe 所在目录）。
inline std::string logPath() {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    auto pos = s.find_last_of("\\/");
    if (pos != std::string::npos) s = s.substr(0, pos + 1);
    return s + "OCR_qf_diagnose.log";
}

// 追加一条带时间戳/进程/线程的日志。
inline void log(const std::string& msg) {
    FILE* f = fopen(logPath().c_str(), "ab");
    if (!f) return;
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
    char buf[1024] = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    log(std::string(buf));
}

} // namespace diag
