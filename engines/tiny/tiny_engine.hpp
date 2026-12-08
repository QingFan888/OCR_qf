// engines/tiny/tiny_engine.hpp
// PP-OCRv6_tiny 引擎：管道调用内置 Python worker.py
#pragma once
#include "../../core/ocr_engine.hpp"
#include "../../core/pipe_reader.hpp"
#include <windows.h>
#include <mutex>
#include <string>
#include <vector>

namespace ocr_qf {

class TinyEngine : public IOcrEngine {
public:
    TinyEngine() = default;
    ~TinyEngine() override;

    bool start(const AppConfig& cfg) override;
    void stop() override;
    OcrResult recognize(const std::vector<unsigned char>& pngBytes) override;
    std::string name() const override { return "tiny"; }

private:
    bool sendLine(const std::string& line);
    // 带超时读一行（委托 core/pipe_reader）；超时返回 false 并置 *timeout。
    bool readLineTimed(std::string& out, DWORD timeoutMs, bool* timeout);

    HANDLE hStdIn_ = nullptr;   // 父写（子进程 stdin）
    HANDLE hStdOut_ = nullptr;  // 父读（子进程 stdout）
    HANDLE hProcess_ = nullptr;
    bool running_ = false;
    std::mutex mtx_;

    // ── 管道读超时（2026-12-08，P0-REL2）──
    // 旧 readLine() 无超时，worker 卡死即永久阻塞。现：
    //  · init 响应：120 秒（Python 解释器启动 + paddle 导入 + 模型加载）；
    //  · 单次识别响应：60 秒（tiny 模型 CPU 推理上限）；
    // 超时后终止 worker 并返回错误，调用方可重试/重启自愈。
    static constexpr DWORD kInitTimeoutMs  = 120000u;
    static constexpr DWORD kRecognizeTimeoutMs = 60000u;
};

} // namespace ocr_qf
