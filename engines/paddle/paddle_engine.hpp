// engines/paddle/paddle_engine.hpp
// PaddleOCR-json.exe 管道引擎
#pragma once
#include "../../core/ocr_engine.hpp"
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
    std::string readLine();
    static std::string base64Encode(const std::vector<unsigned char>& data);

    HANDLE hStdIn_ = nullptr;
    HANDLE hStdOut_ = nullptr;
    HANDLE hProcess_ = nullptr;
    bool running_ = false;
    std::mutex mtx_;
};

} // namespace ocr_qf
