// bench/bench_main.cpp
// 分段性能基准：对每个引擎分别测量「启动模型 start / OCR 识别 recognize / 关闭模型 stop」
// 三段耗时，每引擎 N 次取平均与最快值。
//
// 用法：
//   ocr_qf_bench.exe [--image <png>] [--runs N]
//   ocr_qf_bench.exe --mem [--image <png>] [--runs N]
// 默认 image = 当前目录 test_img.png，runs = 3。
//
// 注意：CLI/HTTP/DLL 的门面（runOcr）每次进程启动都重新加载模型；本 benchmark
// 直接调用引擎接口，精确分段 start/recognize/stop，能看清「启动 vs 识别 vs 关闭」
// 各自占比。
//
// ── --mem 内存回落验证模式（2026-12-10 内存排查配套）──
// 用途：验证「多轮 start→recognize→stop 后进程内存是否回落到基线」。
// 采样本进程私有字节（PrivateUsage，GetProcessMemoryInfo），逐轮打印
// 「start 后 / 识别后 / stop 后」三个时刻的内存，并在结尾给出结论：
//   · 末轮 stop 后内存 ≈ 基线（差值 < kMemFallbackToleranceKb）→ 内存回落正常；
//   · 逐轮单调上升且不回落 → 存在泄漏迹象。
// 判读注意：ORT 开了 EnableMemPattern，arena 按历史最大输入形状预留，
// 首轮之后内存可能停在高位（高水位）但不再增长——这属环境性特征，非泄漏；
// 真正的泄漏判据是「跨轮持续增长、stop 后不回落」。
#include "../core/ocr_engine.hpp"
#include "../core/session.hpp"
#include "../core/cli_utils.hpp"
#include "../config/app_config.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <windows.h>
#include <psapi.h>

using ocr_qf::EngineType;

// 与 core/session.hpp 的 kEngineNames 保持一致（2026-12-09：tiny/paddle 移除）。
// 新增引擎时同步追加，循环上界由名字表推导。
static const char* kNames[] = { "ai", "onnx" };

namespace {

using Clock = std::chrono::steady_clock;

double msBetween(const Clock::time_point& a, const Clock::time_point& b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

// ── 内存采样（--mem 模式专用）──
// 取本进程私有字节与峰值工作集。私有字节（PrivateUsage）是判断泄漏的
// 首选指标：不含共享页/映射文件，单调上升即为本进程分配未释放。
// 工作集（WorkingSetSize）含共享页，受系统页面调度影响，仅作辅助观察。
struct MemStat {
    unsigned long long privateKb = 0;   // 私有字节（KB）
    unsigned long long workingSetKb = 0; // 当前工作集（KB）
    unsigned long long peakWorkingSetKb = 0; // 峰值工作集（KB）
};

MemStat sampleMem() {
    MemStat m;
    // PrivateUsage 只在 _PROCESS_MEMORY_COUNTERS_EX 里有（基础版
    // _PROCESS_MEMORY_COUNTERS 没有该字段），故必须用 EX 变体。
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    // GetProcessMemoryInfo 形参是基础版指针；EX 版是其超集，C 风格转换安全。
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        m.privateKb = pmc.PrivateUsage / 1024;
        m.workingSetKb = pmc.WorkingSetSize / 1024;
        m.peakWorkingSetKb = pmc.PeakWorkingSetSize / 1024;
    }
    return m;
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

// ── 内存回落判定（--mem 模式）──
// 判泄漏的核心不是「末轮是否回到基线」，而是「是否随轮次单调增长」：
//   · 高水位（正常）：内存升到某值后稳定，前后半程均值接近；
//   · 泄漏（异常）：内存随轮次持续爬升，后半程均值显著高于前半程。
// 故取「后半程均值 − 前半程均值」作为趋势量，超过阈值判疑似泄漏。
// 阈值取 4MB：单张图识别的临时缓冲/ORT arena 波动通常在 MB 级以内，
// 真泄漏（每轮残留一份会话/元素树）会随轮次线性放大、远超该量级。
constexpr unsigned long long kMemTrendThresholdKb = 4 * 1024;

int runMemMode(ocr_qf::IOcrEngine& engine,
               const ocr_qf::AppConfig& cfg,
               const std::vector<unsigned char>& img,
               int runs, const std::string& image, bool keepalive) {
    ocr_qf::cli::print("=== 内存回落验证模式（--mem" +
                       std::string(keepalive ? " --keepalive" : "") + "）===\n");
    ocr_qf::cli::print("image=" + image + "  runs=" + std::to_string(runs) +
                       (keepalive ? "  [引擎常驻复用，复刻 GUI 路径]" : "  [每轮 stop/start]") + "\n\n");
    ocr_qf::cli::print("轮次 | start后私有 | 识别后私有 | 轮末私有 | 轮末工作集 | 峰值工作集 (KB)\n");

    // 基线：引擎尚未 start 时的私有字节（进程初始占用）。
    const MemStat base = sampleMem();
    ocr_qf::cli::print("基线 | " + std::to_string(base.privateKb) + " KB（引擎未启动）\n");

    // keepalive：复刻 GUI 的引擎常驻复用——start 一次，跨轮只 recognize。
    bool started = false;
    if (keepalive) {
        started = engine.start(cfg);
        if (!started) {
            ocr_qf::cli::print("引擎 start 失败，无法进行内存验证。\n");
            return 4;
        }
    }

    // 每轮「轮末」私有字节（keepalive=识别后；否则 stop 后）。
    std::vector<unsigned long long> endPrivate;
    endPrivate.reserve(runs);

    for (int r = 0; r < runs; ++r) {
        unsigned long long afterStartKb = 0;
        if (!keepalive) {
            const bool ok = engine.start(cfg);
            afterStartKb = sampleMem().privateKb;
            if (!ok) {
                ocr_qf::cli::print("轮 " + std::to_string(r + 1) + " : start 失败，中止。\n");
                return 4;
            }
        }
        ocr_qf::OcrResult res = engine.recognize(img);
        const MemStat afterOcr = sampleMem();
        unsigned long long endPrivateKb = afterOcr.privateKb;
        if (!keepalive) {
            engine.stop();
            endPrivateKb = sampleMem().privateKb;
        }
        endPrivate.push_back(endPrivateKb);

        char line[400];
        std::snprintf(line, sizeof(line),
            "  %2d | %10llu | %10llu | %10llu | %12llu | %12llu%s\n",
            r + 1,
            keepalive ? static_cast<unsigned long long>(0) : afterStartKb,
            afterOcr.privateKb, endPrivateKb,
            afterOcr.workingSetKb, afterOcr.peakWorkingSetKb,
            res.ok ? "" : "  [OCR失败]");
        ocr_qf::cli::print(line);
    }
    if (keepalive) engine.stop();

    // ── 泄漏判定（关键：跳过首轮冷启动高水位）──
    // ORT EnableMemPattern 的 arena 按历史最大输入形状扩容：首轮识别后
    // arena 可能尚未到最大形状，第二轮遇到更大形状时一次性扩容到高位，
    // 之后稳定。若用「后半程均值 − 前半程均值」会把首轮低值当成趋势起点，
    // 产生假阳性。故改用「末 3 轮均值 − 第 2 轮起（索引1）的值」：
    //   · 高水位（正常）：第 2 轮已到高位，末 3 轮与之接近 → 增量≈0；
    //   · 泄漏（异常）：内存随轮次线性爬升，末 3 轮显著高于第 2 轮 → 增量大。
    const size_t n = endPrivate.size();
    const size_t tailN = (n >= 3) ? 3 : n;          // 末 3 轮（样本不足则全用）
    unsigned long long sumTail = 0;
    for (size_t i = n - tailN; i < n; ++i) sumTail += endPrivate[i];
    const unsigned long long tailMean = (tailN > 0) ? sumTail / tailN : 0;
    // 趋势基准：第 2 轮（索引1）的值；只有一轮时退化为与基线比。
    const unsigned long long trendBase = (n >= 2) ? endPrivate[1] : base.privateKb;
    const long long trend = static_cast<long long>(tailMean) -
                            static_cast<long long>(trendBase);
    const long long deltaVsBase = static_cast<long long>(endPrivate.back()) -
                                  static_cast<long long>(base.privateKb);

    ocr_qf::cli::print("\n轮末私有字节相对基线增量: " + std::to_string(deltaVsBase) + " KB\n");
    ocr_qf::cli::print("趋势量（末 " + std::to_string(tailN) + " 轮均值 − 第 " +
                       std::to_string(n >= 2 ? 2 : 1) + " 轮值）: " + std::to_string(trend) + " KB\n");
    if (trend > static_cast<long long>(kMemTrendThresholdKb)) {
        ocr_qf::cli::print("结论: 内存随轮次持续爬升（趋势量超过 " +
                           std::to_string(kMemTrendThresholdKb) + " KB 阈值）——疑似泄漏，"
                           "需检查引擎 stop()/recognize 的释放路径与 GUI 元素树重建 churn。\n");
        return 1;
    }
    ocr_qf::cli::print("结论: 内存稳定（趋势量在阈值内，未随轮次单调增长）。\n");
    if (deltaVsBase > static_cast<long long>(kMemTrendThresholdKb)) {
        ocr_qf::cli::print("注: 相对基线有 " + std::to_string(deltaVsBase) +
                           " KB 增量但不再增长——属 ORT EnableMemPattern arena 高水位 / "
                           "CRT 堆保留的环境性特征，非泄漏。\n");
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::string image = "test_img.png";
    int runs = 3;
    bool memMode = false;
    bool keepalive = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--image" && i + 1 < argc) image = argv[++i];
        else if (a == "--runs" && i + 1 < argc) runs = std::atoi(argv[++i]);
        else if (a == "--mem") memMode = true;
        else if (a == "--keepalive") keepalive = true;
    }

    const std::string base = ocr_qf::cli::exeDir();
    ocr_qf::AppConfig cfg = ocr_qf::loadRuntimeConfig(base, "");

    std::vector<unsigned char> img;
    if (!ocr_qf::cli::readFileBytes(image, img)) {
        ocr_qf::cli::print("错误: 无法读取图片 '" + image + "'\n");
        return 7;
    }

    // ── --mem 模式：内存回落验证（只验 onnx，泄漏主战场）──
    if (memMode) {
        cfg.engine = EngineType::Onnx;
        auto engine = ocr_qf::createOcrEngine(cfg);
        if (!engine) {
            ocr_qf::cli::print("onnx 引擎工厂不可用，无法进行内存验证。\n");
            return 4;
        }
        return runMemMode(*engine, cfg, img, runs, image, keepalive);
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
