// core/pipe_reader.hpp
// 带超时保护的子进程管道读取工具（Windows）。
//
// 背景（2026-12-08，P0-REL1/REL2 修复）：
// paddle / tiny 引擎通过 stdin/stdout 管道与子进程（PaddleOCR-json.exe /
// python worker.py）通信。旧实现的 readLine() 对匿名管道做逐字节同步
// ReadFile：管道无数据时线程永久挂起——子进程一旦卡死（模型加载挂起、
// 死循环、调试断点等），调用方（GUI 工作线程 / HTTP 服务线程 / CLI）
// 也随之永久阻塞，无法自愈。
//
// 本模块的对策：读管道前先给子进程进程句柄设超时
// （SetHandleInformation + 每次等待前重设），等待超时即返回失败，
// 调用方据此终止子进程并重启。逐字节读保留——匿名管道不保证原子性，
// 分块读可能截断多字节 UTF-8 字符，逐字节是两引擎 JSON 协议既有契约。
#pragma once
#include <windows.h>
#include <string>

namespace ocr_qf {

// 带超时的子进程管道读取结果
enum class PipeReadStatus {
    Ok,       // 成功读到换行符（行内容已写入 out，不含 \n/\r）
    Timeout,  // 整行在 timeoutMs 内未读完 → 调用方应终止并重启子进程
    Broken,   // 管道被对端关闭 / 读失败 / 句柄无效
    Eof,      // 未读到任何字节管道即关闭（子进程已退出且无输出）
};

// 从 hStdOut 读一行（以 '\n' 结尾，兼容 '\r\n'），整行最多 timeoutMs。
// 实现要点：
//  · hProcess 非空时，每次阻塞等待前把超时重新设到进程句柄上——
//    SetHandleInformation 对匿名管道句柄无效，但进程句柄可以；
//    等待返回 WAIT_TIMEOUT 即判定整行超时（保守：半行也视为超时）。
//  · 行内容上限 kPipeLineMaxBytes（16MB）：超过即判 Broken，
//    防止子进程异常输出撑爆内存。
//  · 不修改 out 之外的任何状态；线程安全由调用方（引擎的 mutex）保证。
PipeReadStatus readLineTimed(HANDLE hStdOut, HANDLE hProcess,
                             std::string& out, DWORD timeoutMs);

} // namespace ocr_qf