// bench/bench_main.cpp
// 分段性能基准：对每个引擎分别测量「启动模型 start / OCR 识别 recognize / 关闭模型 stop」
// 三段耗时，每引擎 N 次取平均与最快值。
//
// 用法：
//   ocr_qf_bench.exe [--image <png>] [--runs N]
// 默认 image = 当前目录 test_img.png，runs = 3。
//
// 注意：CLI/HTTP/DLL 的门面（runOcr）每次进程启动都重新加载模型；本 benchmark
// 直接调用引擎接口，精确分段 start/recognize/stop，能看清「启动 vs 识别 vs 关闭」
// 各自占比。
#include "../core/ocr_engine.hpp"
#include "../core/session.hpp"
#include "../core/cli_utils.hpp"
#include "../config/app_config.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using ocr_qf::EngineType;

// 与 core/session.hpp 的 kEngineNames 保持一致（2026-12-09：tiny/paddle 移除）。
// 新增引擎时同步追加，循环上界由名字表推导。
static const char* kNames[] = { "ai", "onnx" };

namespace {

using Clock = std::chrono::steady_clock;

double msBetween(const Clock::time_point& a, const Clock::time_point& b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

struct Segment {
    double start_ms = 0;   // 启动模型（start）
    double ocr_ms = 0;     // OCR 识别（recognize）
    double stop_ms = 0;    // 关闭模型（stop）
    bool   started = false;
    bool   ocr_ok = false;
    int    blocks = 0;
    std::string error;
};

// 单次完整 start→recognize→stop，返回三段耗时
Segment runOnce(ocr_qf::IOcrEngine& engine,
                const ocr_qf::AppConfig& cfg,
                const std::vector<unsigned char>& img) {
    Segment s;
    const auto t0 = Clock::now();
    s.started = engine.start(cfg);
    const auto t1 = Clock::now();
    if (!s.started) {
        s.start_ms = msBetween(t0, t1);
        s.error = "start failed";
        return s;
    }
    s.start_ms = msBetween(t0, t1);

    ocr_qf::OcrResult res = engine.recognize(img);
    const auto t2 = Clock::now();
    s.ocr_ms = msBetween(t1, t2);
    s.ocr_ok = res.ok;
    s.blocks = static_cast<int>(res.blocks.size());
    if (!res.ok) s.error = res.error;

    engine.stop();
    const auto t3 = Clock::now();
    s.stop_ms = msBetween(t2, t3);
    return s;
}

} // namespace

int main(int argc, char** argv) {
    std::string image = "test_img.png";
    int runs = 3;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--image" && i + 1 < argc) image = argv[++i];
        else if (a == "--runs" && i + 1 < argc) runs = std::atoi(argv[++i]);
    }

    const std::string base = ocr_qf::cli::exeDir();
    ocr_qf::AppConfig cfg = ocr_qf::loadRuntimeConfig(base, "");

    std::vector<unsigned char> img;
    if (!ocr_qf::cli::readFileBytes(image, img)) {
        ocr_qf::cli::print("错误: 无法读取图片 '" + image + "'\n");
        return 7;
    }

    ocr_qf::cli::print("=== OCR 引擎分段性能基准 ===\n");
    ocr_qf::cli::print("image=" + image + "  runs=" + std::to_string(runs) + "\n\n");

    // 循环上界由名字表推导（增删引擎自适应，避免硬编码失配）
    constexpr int nEngines = static_cast<int>(sizeof(kNames) / sizeof(kNames[0]));
    for (int e = 0; e < nEngines; ++e) {
        cfg.engine = static_cast<EngineType>(e);
        auto engine = ocr_qf::createOcrEngine(cfg);
        if (!engine) {
            ocr_qf::cli::print(std::string(kNames[e]) + " : (factory 未支持)\n");
            continue;
        }

        double sumStart = 0, sumOcr = 0, sumStop = 0;
        double minStart = 1e18, minOcr = 1e18, minStop = 1e18;
        bool anyStarted = false, allOcrOk = true;
        int blocks = 0;
        std::string err;
        for (int r = 0; r < runs; ++r) {
            Segment s = runOnce(*engine, cfg, img);
            if (s.started) {
                anyStarted = true;
                sumStart += s.start_ms;
                sumOcr += s.ocr_ms;
                sumStop += s.stop_ms;
                if (s.start_ms < minStart) minStart = s.start_ms;
                if (s.ocr_ms < minOcr) minOcr = s.ocr_ms;
                if (s.stop_ms < minStop) minStop = s.stop_ms;
                if (!s.ocr_ok) allOcrOk = false;
                if (s.ocr_ok) blocks = s.blocks;
                else err = s.error;
            } else {
                allOcrOk = false;
                err = s.error;
            }
        }
        engine.reset();

        if (!anyStarted) {
            ocr_qf::cli::print(std::string(kNames[e]) + " : start 失败 — " + err + "\n");
            continue;
        }
        const double avgS = sumStart / runs;
        const double avgO = sumOcr / runs;
        const double avgT = sumStop / runs;
        const double avgTotal = avgS + avgO + avgT;
        const std::string status = allOcrOk ? "(ok)" : ("(fail) " + err);
        char line[320];
        std::snprintf(line, sizeof(line),
            "%-8s | 启动模型 start=%9.1fms (min %9.1f) | OCR识别 ocr=%9.1fms (min %9.1f) | 关闭模型 stop=%9.1fms (min %9.1f) | total=%9.1fms | blocks=%d %s",
            kNames[e],
            avgS, minStart, avgO, minOcr, avgT, minStop,
            avgTotal, blocks,
            status.c_str());
        ocr_qf::cli::print(std::string(line) + "\n");
    }
    return 0;
}
