// engines/tiny/tiny_engine.cpp
// PP-OCRv6_tiny 引擎实现：stdin/stdout 逐行 JSON 协议
#include "tiny_engine.hpp"
#include "../../core/pipe_utils.hpp"
#include "../../core/json_extract.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace ocr_qf {
namespace {

// 注：base64Encode / appendUtf8 / utf8ToWide 已收敛到 core/pipe_utils
//（P2-MAINT1）；JSON 提取（jsonStr/jsonCode/jsonArray/parseBlocks）已收敛到
// core/json_extract（M1，2026-12-08）——本文件只保留 tiny 协议流程。

} // namespace

TinyEngine::~TinyEngine() { stop(); }

bool TinyEngine::sendLine(const std::string& line) {
    if (!running_ || !hStdIn_) return false;
    std::string data = line + "\n";
    DWORD written = 0;
    return WriteFile(hStdIn_, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0;
}

// 带超时读一行：委托 core/pipe_reader::readLineTimed（等待依据进程句柄）。
// 返回 false 表示未读到完整行：*timeout=true 为超时（worker 卡死），
// false 为管道断开/worker 退出。调用方据此终止 worker。
bool TinyEngine::readLineTimed(std::string& out, DWORD timeoutMs, bool* timeout) {
    PipeReadStatus st = ::ocr_qf::readLineTimed(hStdOut_, hProcess_, out, timeoutMs);
    if (timeout) *timeout = (st == PipeReadStatus::Timeout);
    return st == PipeReadStatus::Ok;
}

bool TinyEngine::start(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (running_) return true;
    std::wstring cmd = L"\"" + utf8ToWide(cfg.venv_python) + L"\" \"" + utf8ToWide(cfg.tiny_worker) + L"\"";
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE rin = nullptr, win = nullptr, rout = nullptr, wout = nullptr;
    if (!CreatePipe(&rin, &win, &sa, 0)) return false;
    if (!CreatePipe(&rout, &wout, &sa, 0)) { CloseHandle(rin); CloseHandle(win); return false; }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = rin; si.hStdOutput = wout;
    si.hStdError = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mc(cmd.begin(), cmd.end()); mc.push_back(L'\0');
    if (!CreateProcessW(nullptr, mc.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rin); CloseHandle(win); CloseHandle(rout); CloseHandle(wout);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return false;
    }
    hStdIn_ = win; hStdOut_ = rout; hProcess_ = pi.hProcess;
    CloseHandle(pi.hThread); CloseHandle(rin); CloseHandle(wout);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    running_ = true;
    // 内置轻量运行时为 CPU 版 PaddlePaddle（无 CUDA），固定走 CPU。
    // 如需 GPU 加速，把 config.ini 的 venv_python 指向外部 GPU venv 即可。
    if (!sendLine("{\"cmd\":\"init\",\"config\":{\"device\":\"cpu\"}}")) { stop(); return false; }
    // 带超时等 init 响应：worker 启动/模型加载卡死时不再无限等待（P0-REL2）。
    std::string resp;
    bool timedOut = false;
    if (!readLineTimed(resp, kInitTimeoutMs, &timedOut) || jsonExtractNumber(resp, "code") != 100) {
        stop();
        return false;
    }
    return true;
}

OcrResult TinyEngine::recognize(const std::vector<unsigned char>& pngBytes) {
    std::lock_guard<std::mutex> lk(mtx_);
    OcrResult r;
    if (!running_) { r.error = "tiny 引擎未启动"; return r; }
    std::string b64 = base64Encode(pngBytes);
    if (!sendLine("{\"cmd\":\"ocr\",\"type\":\"base64\",\"data\":\"" + b64 + "\"}")) {
        r.error = "写入 worker 失败"; return r;
    }
    // 带超时读响应：worker 卡死（推理挂起/崩溃未关管道）时不再永久阻塞，
    // 超时即终止 worker 并返回错误（P0-REL2）。
    std::string resp;
    bool timedOut = false;
    if (!readLineTimed(resp, kRecognizeTimeoutMs, &timedOut)) {
        stop();
        r.error = timedOut ? "tiny worker 响应超时（进程已终止）"
                           : "tiny worker 管道断开（进程可能已崩溃）";
        return r;
    }
    int code = jsonExtractNumber(resp, "code");
    if (code == 101) { r.ok = true; return r; }
    if (code != 100) { r.error = "worker 返回码 " + std::to_string(code); return r; }
    r.blocks = jsonParseBlocks(jsonExtractArray(resp, "data"));
    // worker 输出顺序不保证阅读顺序，按行聚类重排
    r.sortInReadingOrder();
    r.ok = true;
    return r;
}

void TinyEngine::stop() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!running_) return;
    running_ = false;
    if (hStdIn_) { sendLine("{\"cmd\":\"exit\"}"); CloseHandle(hStdIn_); hStdIn_ = nullptr; }
    if (hStdOut_) { CloseHandle(hStdOut_); hStdOut_ = nullptr; }
    if (hProcess_) {
        if (WaitForSingleObject(hProcess_, 3000) == WAIT_TIMEOUT) TerminateProcess(hProcess_, 1);
        CloseHandle(hProcess_); hProcess_ = nullptr;
    }
}

} // namespace ocr_qf