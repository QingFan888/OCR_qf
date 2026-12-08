// core/pipe_reader.cpp
// 带超时保护的子进程管道读取实现（见 pipe_reader.hpp 说明）。
//
// P2-3（2026-12-08）：旧实现逐字节 ReadFile(hStdOut, &c, 1, ...)，
// 每字节一次系统调用，paddle/tiny 引擎输出大 JSON 时开销显著。
// 改为 4KB 块读取 + 缓冲内扫描，语义与旧实现完全一致：
//   · 遇 '\n' → Ok（行结束）；'\r' 跳过；其余追加到 out；
//   · out 超 16MB → Broken（子进程异常）；
//   · 等待预算/超时/EOF 判定逻辑不变。
#include "pipe_reader.hpp"

namespace ocr_qf {
namespace {

// 单行输出上限：识别响应 JSON（含多块坐标文本）实测远小于此值，
// 16MB 足够；超限视为子进程异常，判 Broken 由调用方重启。
constexpr DWORD kPipeLineMaxBytes = 16u * 1024u * 1024u;
// 单次等待的最长时间片（1 秒）：分片等待便于累计预算控制与未来扩展取消。
constexpr DWORD kWaitSliceMs = 1000u;
// 块读取缓冲大小（P2-3）：4KB 与 ReadFile 默认对齐，大块减少系统调用次数。
constexpr DWORD kReadBufSize = 4096u;

} // namespace

PipeReadStatus readLineTimed(HANDLE hStdOut, HANDLE hProcess,
                             std::string& out, DWORD timeoutMs) {
    out.clear();
    if (!hStdOut) return PipeReadStatus::Broken;

    DWORD elapsed = 0;      // 已消耗的等待预算
    bool sawAnyByte = false;

    // 从管道读取一块数据并消费：返回 true 表示遇到 '\n'（行结束）。
    // buf 为本次读到的字节；n 为实际读取数。消费逻辑与旧逐字节版一致。
    auto consume = [&](const char* buf, DWORD n) -> bool {
        for (DWORD i = 0; i < n; ++i) {
            const char c = buf[i];
            sawAnyByte = true;
            if (c == '\n') return true;
            if (c != '\r') out += c;
            if (out.size() > kPipeLineMaxBytes) return false;  // 超限单独判定
        }
        return false;
    };

    while (true) {
        // ── 1) 管道有数据 → 立即块消费，不消耗等待预算 ──
        DWORD avail = 0;
        if (PeekNamedPipe(hStdOut, nullptr, 0, nullptr, &avail, nullptr)) {
            while (avail > 0) {
                char buf[kReadBufSize];
                DWORD n = 0;
                const DWORD toRead = avail < kReadBufSize ? avail : kReadBufSize;
                if (!ReadFile(hStdOut, buf, toRead, &n, nullptr) || n == 0) break;
                if (consume(buf, n)) return PipeReadStatus::Ok;
                if (out.size() > kPipeLineMaxBytes) return PipeReadStatus::Broken;
                avail -= n;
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

        // 进程已退出：把残留缓冲块读完再判定
        while (true) {
            DWORD left = 0;
            PeekNamedPipe(hStdOut, nullptr, 0, nullptr, &left, nullptr);
            if (left == 0) break;
            char buf[kReadBufSize];
            DWORD n = 0;
            const DWORD toRead = left < kReadBufSize ? left : kReadBufSize;
            if (!ReadFile(hStdOut, buf, toRead, &n, nullptr) || n == 0) break;
            if (consume(buf, n)) return PipeReadStatus::Ok;
            if (out.size() > kPipeLineMaxBytes) return PipeReadStatus::Broken;
        }
        return sawAnyByte ? PipeReadStatus::Broken : PipeReadStatus::Eof;
    }
}

} // namespace ocr_qf