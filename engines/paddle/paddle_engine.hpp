// engines/paddle/paddle_engine.hpp
// PaddleOCR-json.exe 管道引擎
#pragma once
#include "../../core/ocr_engine.hpp"
#include "../../core/pipe_reader.hpp"
#include <windows.h>
#include <mutex>
#include <string>
#include <vector>

namespace ocr_qf {

class PaddleEngine : public IOcrEngine {
public:
    PaddleEngine() = default;
    ~PaddleEngine() override;

    bool start(const AppConfig& cfg) override;
    void stop() override;
    OcrResult recognize(const std::vector<unsigned char>& pngBytes) override;
    std::string name() const override { return "paddle"; }

private:
    bool sendLine(const std::string& line);
    // 带超时读一行（委托 core/pipe_reader）；超时返回 false 并置 *timeout。
    bool readLineTimed(std::string& out, DWORD timeoutMs, bool* timeout);

    HANDLE hStdIn_ = nullptr;
    HANDLE hStdOut_ = nullptr;
    HANDLE hProcess_ = nullptr;
    bool running_ = false;
    std::mutex mtx_;

    // ── 管道读超时（2026-12-08，P0-REL1）──
    // 旧 readLine() 无超时，子进程卡死即永久阻塞。现：
    //  · 初始化等待（模型加载）：单行 120 秒，覆盖 CPU 端模型冷启动；
    //  · 单次识别响应：单行 60 秒，覆盖大图分块推理；
    // 超时后 terminate 子进程并返回错误，调用方可重试/重启自愈。
    static constexpr DWORD kInitTimeoutMs  = 120000u;
    static constexpr DWORD kRecognizeTimeoutMs = 60000u;
};

} // namespace ocr_qf
