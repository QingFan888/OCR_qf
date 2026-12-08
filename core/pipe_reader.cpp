// core/pipe_reader.cpp
// 带超时保护的子进程管道读取实现（见 pipe_reader.hpp 说明）。
#include "pipe_reader.hpp"

namespace ocr_qf {
namespace {

// 单行输出上限：识别响应 JSON（含多块坐标文本）实测远小于此值，
// 16MB 足够；超限视为子进程异常，判 Broken 由调用方重启。
constexpr DWORD kPipeLineMaxBytes = 16u * 1024u * 1024u;
// 单次等待的最长时间片（1 秒）：分片等待便于累计预算控制与未来扩展取消。
constexpr DWORD kWaitSliceMs = 1000u;

} // namespace

PipeReadStatus readLineTimed(HANDLE hStdOut, HANDLE hProcess,
                             std::string& out, DWORD timeoutMs) {
    out.clear();
    if (!hStdOut) return PipeReadStatus::Broken;

    DWORD elapsed = 0;      // 已消耗的等待预算
    bool sawAnyByte = false;
    char c;
    DWORD n = 0;

    while (true) {
        // ── 1) 管道有数据 → 立即消费，不消耗等待预算 ──
        DWORD avail = 0;
        if (PeekNamedPipe(hStdOut, nullptr, 0, nullptr, &avail, nullptr)) {
            while (avail > 0) {
                n = 0;
                if (!ReadFile(hStdOut, &c, 1, &n, nullptr) || n == 0) break;
                sawAnyByte = true;
                if (c == '\n') return PipeReadStatus::Ok;
                if (c != '\r') out += c;
                if (out.size() > kPipeLineMaxBytes) return PipeReadStatus::Broken;
                --avail;
            }
            // 消费完当前缓冲后重新探查（外层循环），或管道已空进入等待
            if (avail > 0) continue;
        }

        // ── 2) 管道空（或 Peek 失败）→ 检查预算后带超时等待 ──
        if (elapsed >= timeoutMs) return PipeReadStatus::Timeout;
        DWORD budget = timeoutMs - elapsed;
        DWORD slice = budget < kWaitSliceMs ? budget : kWaitSliceMs;

        // 等待依据：优先进程句柄（可设超时）；无进程句柄时兜底等管道。
        HANDLE hWait = hProcess ? hProcess : hStdOut;
        DWORD waitRes = WaitForSingleObject(hWait, slice);
        elapsed += slice;

        if (waitRes == WAIT_TIMEOUT) {
            // 超时：进程仍活着但整行未送达 → 判超时，调用方终止并重启子进程。
            // 注意：即使已收到半行（sawAnyByte=true）也判 Timeout——
            // 半行不是合法协议消息，交给调用方走统一的超时恢复路径。
            return PipeReadStatus::Timeout;
        }
        if (waitRes != WAIT_OBJECT_0) return PipeReadStatus::Broken;

        // 进程已退出：把残留缓冲读完再判定
        DWORD left = 0;
        PeekNamedPipe(hStdOut, nullptr, 0, nullptr, &left, nullptr);
        while (left > 0) {
            n = 0;
            if (!ReadFile(hStdOut, &c, 1, &n, nullptr) || n == 0) break;
            sawAnyByte = true;
            if (c == '\n') return PipeReadStatus::Ok;
            if (c != '\r') out += c;
            if (out.size() > kPipeLineMaxBytes) return PipeReadStatus::Broken;
            --left;
            PeekNamedPipe(hStdOut, nullptr, 0, nullptr, &left, nullptr);
        }
        return sawAnyByte ? PipeReadStatus::Broken : PipeReadStatus::Eof;
    }
}

} // namespace ocr_qf