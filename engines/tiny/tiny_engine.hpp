// engines/tiny/tiny_engine.hpp
// PP-OCRv6_tiny 引擎：管道调用内置 Python worker.py
#pragma once
#include "../../core/ocr_engine.hpp"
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
    std::string readLine();
    static std::string base64Encode(const std::vector<unsigned char>& data);

    HANDLE hStdIn_ = nullptr;   // 父写（子进程 stdin）
    HANDLE hStdOut_ = nullptr;  // 父读（子进程 stdout）
    HANDLE hProcess_ = nullptr;
    bool running_ = false;
    std::mutex mtx_;
};

} // namespace ocr_qf
