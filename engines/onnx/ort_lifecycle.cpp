// engines/onnx/ort_lifecycle.cpp
// onnx 引擎生命周期：ORT 动态加载（LoadLibrary → OrtGetApiBase → GetApi）、
// 会话创建（det/rec）、CUDA/CPU 执行器注册、资源释放。
//
// 2026-12-09 从 ort_engine.cpp 拆出（R 大文件治理）：原 start/stop 与主流程
// 混在单文件，职责分离后本文件只负责「引擎起停与 ORT 句柄生命周期」。
// 共享常量与辅助函数见 ort_internal.hpp。
#include "ort_engine.hpp"

#include "ort_internal.hpp"
#include "deps/include/onnxruntime_c_api.h"
#include "../../config/app_config.hpp"
#include "../../app/diag_log.hpp"   // arena 上限注册/关闭失败的诊断日志（受 diag.enabled 控制）

#include <string>
#include <vector>

namespace ocr_qf {

// ════════════════════ 生命周期 ════════════════════

OnnxEngine::~OnnxEngine() { stop(); }

bool OnnxEngine::start(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (running_) return true;

    char modPath[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, modPath, MAX_PATH);
    std::string base = modPath;
    auto slash = base.find_last_of('\\');
    if (slash != std::string::npos) base = base.substr(0, slash + 1);

    std::vector<std::string> candidates;
    if (!cfg.onnx_runtime.empty()) candidates.push_back(cfg.onnx_runtime);
    candidates.push_back(base + "runtime/onnxruntime.dll");
    candidates.push_back(base + "engines/onnx/runtime/onnxruntime.dll");
    candidates.push_back(base + "onnxruntime.dll");
    std::string dllPath;
    for (auto& p : candidates) {
        if (!p.empty() && GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES &&
            (GetFileAttributesA(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY) == 0) { dllPath = p; break; }
    }
    if (dllPath.empty()) dllPath = "onnxruntime.dll";

    hOrt_ = LoadLibraryA(dllPath.c_str());
    if (!hOrt_) return false;

    auto pGetApiBase = reinterpret_cast<const OrtApiBase*(*)()>(
        GetProcAddress(hOrt_, "OrtGetApiBase"));
    if (!pGetApiBase) { FreeLibrary(hOrt_); hOrt_ = nullptr; return false; }
    apiBase_ = pGetApiBase();
    ort_ = apiBase_->GetApi(ORT_API_VERSION);
    if (!ort_) { FreeLibrary(hOrt_); hOrt_ = nullptr; apiBase_ = nullptr; return false; }

    pfnCpuEP_ = reinterpret_cast<PfnCpuEP>(
        GetProcAddress(hOrt_, "OrtSessionOptionsAppendExecutionProvider_CPU"));

    std::string modelDir = cfg.onnx_model_dir;
    if (!modelDir.empty() && modelDir.back() != '\\' && modelDir.back() != '/') modelDir += "\\";
    detModelPath_ = modelDir + "det/det.onnx";
    recModelPath_ = modelDir + "rec/rec.onnx";

    // 分块块大小快照：0/负值 = 关闭（整图检测）。recognize 内还会再钳制一次。
    tileCfgSize_ = cfg.det_tile_size;
    // 二次识别快照：recognize 每次再读一次，运行中改设置即时生效。
    refineEnabled_ = cfg.rec_refine;
    refineThreshold_ = cfg.rec_refine_threshold;
    // 低置信块定向增强预处理开关（同 refine 策略，即时生效）。
    recEnhance_ = cfg.rec_enhance;
    // 会话选项快照：仅 CreateSession 时生效，运行中改配置需重启引擎。
    // intraThreads_ 0 = 不设置（ORT 默认=逻辑核数）；graphOpt_ 0=ORT_ALL / 1=ORT_EXTENDED。
    // ⚠ 2026-12-10（方案 A）：0（自动）在核多的机器上是卡顿源——ORT 的 intra-op
    //   线程池随 CreateSession 创建后进程生命周期常驻，idle 也占满调度配额。
    //   这里把 0 归一到 min(逻辑核数, kAutoIntraThreadsCap)；用户显式配置的值
    //（>0）原样透传，不被上限覆盖。归一只影响「实际传给 ORT 的值」，
    //   cfg.rec_intra_threads 与 GUI 输入框仍显示用户原值（0=自动），语义不变。
    intraThreads_ = ocr_qf::resolveIntraThreads(cfg.rec_intra_threads);
    graphOpt_ = cfg.rec_graph_opt;
    // arena 上限快照（2026-12-10）：0=关闭上界；>0=arena 内存上限（MB）。
    arenaLimitMb_ = cfg.rec_arena_limit_mb;

    OrtStatus* st = ort_->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "ocr_qf", &env_);
    if (st) { ort_->ReleaseStatus(st); return false; }

    // ── 带上限的内存 arena（2026-12-10）──
    // 背景：EnableMemPattern 的默认 arena 按「历史最大输入形状」扩容并驻留，
    //   单次超大截图可把私有字节撑到数 GB 且不回落（实测 15GB）。
    //   这里在 arenaLimitMb_>0 时创建一个带上限的 arena 分配器并注册到 env，
    //   det/rec 两个 session 共用；超过上限后 ORT 回落按需分配，内存有界。
    //   arenaLimitMb_==0 时不创建（保持旧行为），arenaAlloc_ 保持 nullptr。
    //
    //   ⚠ 实测教训（2026-12-10，bench A/B）：只靠 CreateAndRegisterAllocator
    //   注册 env 级 allocator 拦不住暴涨——mem_pattern 的分配规划走 session
    //   默认 allocator，env 注册的 allocator 并不接管它，2048MB 上限下大区域
    //   识别仍冲到 5.5GB。因此必须同时：
    //   1) 注册 env 级带上限 arena（本段）；
    //   2) 会话选项 DisableCpuMemArena（见下）——关掉 session 默认 arena，
    //      让分配落到已注册的带上限 allocator / 默认分配器上。
    if (arenaLimitMb_ > 0) {
        // 先建 CPU MemoryInfo（CreateAndRegisterAllocator 需要；stop 前复用给 cpuMemInfo_）
        OrtMemoryInfo* allocMemInfo = nullptr;
        st = ort_->CreateMemoryInfo("Cpu", OrtDeviceAllocator, 0, OrtMemTypeDefault, &allocMemInfo);
        if (st) { ort_->ReleaseStatus(st); return false; }
        // 创建带上限的 arena：max_mem 单位是字节。
        // 扩展策略用 kSameAsRequested(1)：按请求量精确扩容，避免 kNextPowerOfTwo
        // 的 2 倍预留把上限内的空间提前吃掉。
        OrtArenaCfg* arenaCfg = nullptr;
        const size_t maxBytes = static_cast<size_t>(arenaLimitMb_) * 1024 * 1024;
        st = ort_->CreateArenaCfg(maxBytes, /*arena_extend_strategy=*/1,
                                  /*initial_chunk_size_bytes=*/-1,
                                  /*max_dead_bytes_per_chunk=*/-1, &arenaCfg);
        if (st) { ort_->ReleaseMemoryInfo(allocMemInfo); ort_->ReleaseStatus(st); return false; }
        // 注册到 env：此后该 env 下 session 的 CPU 分配走这个带上限的 arena。
        st = ort_->CreateAndRegisterAllocator(env_, allocMemInfo, arenaCfg);
        ort_->ReleaseArenaCfg(arenaCfg);   // 注册后 cfg 可释放（allocator 内部已拷贝）
        if (st) {
            // 注册失败不致命：回落旧行为（无上限），但必须把错误打出来——
            // 上一版静默失败导致「配置了上限却毫无效果」排查了半天。
            diag::logFormat("ORT arena limit FAILED to register (limit=%d MB): %s",
                          arenaLimitMb_, ortError(st).c_str());
            ort_->ReleaseStatus(st);
            ort_->ReleaseMemoryInfo(allocMemInfo);
            // allocMemInfo 不释放：留作 cpuMemInfo_（runSession 仍需要）
            cpuMemInfo_ = allocMemInfo;
        } else {
            cpuMemInfo_ = allocMemInfo;   // 复用为 runSession 的 MemoryInfo（stop 时释放）
            diag::logFormat("ORT arena limit registered: %d MB (max=%zu bytes)",
                          arenaLimitMb_, maxBytes);
        }
    }

    OrtSessionOptions* options = nullptr;
    st = ort_->CreateSessionOptions(&options);
    if (st) { ort_->ReleaseStatus(st); return false; }

    // ── 会话选项（仅 onnx 引擎生效；改配置需重启引擎）──
    // 1) intra-op 线程数：CPU EP 单次推理的算子内并行度。
    //    intraThreads_ 已由 resolveIntraThreads 归一（0=自动 → min(逻辑核数, cap=8)），
    //    故此处恒 > 0，总是显式设置——避免 ORT 按逻辑核数铺满常驻线程池拖垮 GUI。
    //    实测（32 核机器，800×640 图）：默认 32 线程 ~381ms，4 线程 ~56ms（约 8 倍）。
    if (intraThreads_ > 0) {
        OrtStatus* stT = ort_->SetIntraOpNumThreads(options, intraThreads_);
        // 设置失败不致命：回落 ORT 默认线程数，仅影响性能。
        if (stT) ort_->ReleaseStatus(stT);
    }
    // 2) 图优化等级：默认 ORT_ENABLE_ALL（基础算子融合/常量折叠等）。
    //    ORT_EXTENDED 启用图分割等高级优化（编译期开销略增、推理更快）；
    //    其他值一律回落 ORT_ENABLE_ALL。
    {
        GraphOptimizationLevel lvl = (graphOpt_ == 1) ? ORT_ENABLE_EXTENDED
                                                      : ORT_ENABLE_ALL;
        OrtStatus* stO = ort_->SetSessionGraphOptimizationLevel(options, lvl);
        if (stO) ort_->ReleaseStatus(stO);
    }
    // 3) 内存模式优化与 arena 上界的联动（2026-12-10 方案 A）：
    //   · 默认（arenaLimitMb_==0）：启用 EnableMemPattern。输入 shape 相同时
    //     （rec 固定 H=48，宽度常为 32 倍数）可复用内部内存分配，减少 Run 时
    //     的分配开销。det/rec 均为 Sequential 模式，可用。
    //   · arena 上限开启（arenaLimitMb_>0）：MemPattern 与 arena 上限互斥，必须同时关掉：
    //     a) 关 MemPattern：MemPattern 的内存规划依赖 arena 做复用；关 arena 后
    //        规划落点变成堆，且中间结果保留引用直到 Run 结束才释放，28 块 det
    //        串行推理的中间张量层层叠加，瞬时峰值被放大（实测 4.5GB）。
    //     b) 关 session 默认 arena（DisableCpuMemArena）：只注册 env 级带上限
    //        allocator 而不动 session 默认 arena 时，大区域识别仍冲到 5.5GB
    //        （上限完全没生效）；session 默认 arena 才是 mem_pattern 分配规划的
    //        实际落点。关掉后分配落到上面注册的带上限 allocator，上限才真正生效。
    //   两者配合让内存变成「按需分配、用完即还」，瞬时峰值与驻留双双受控。
    if (arenaLimitMb_ > 0) {
        OrtStatus* stD = ort_->DisableMemPattern(options);
        if (stD) {
            diag::logFormat("ORT DisableMemPattern failed: %s", ortError(stD).c_str());
            ort_->ReleaseStatus(stD);
        }
        OrtStatus* stA = ort_->DisableCpuMemArena(options);
        if (stA) {
            diag::logFormat("ORT DisableCpuMemArena failed: %s", ortError(stA).c_str());
            ort_->ReleaseStatus(stA);
        }
    } else {
        OrtStatus* stM = ort_->EnableMemPattern(options);
        if (stM) ort_->ReleaseStatus(stM);
    }

    // GPU：仅当 CUDA provider 动态库（onnxruntime_providers_cuda.dll）存在时才注册 CUDA EP，
    // 否则 CreateSession 会因找不到该 dll 而失败（ORT 1.23 的 CUDA EP 走独立 provider dll）。
    // 检查 exe 目录与 runtime 目录两处。
    auto fileExists = [](const std::string& p) {
        DWORD a = GetFileAttributesA(p.c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    bool cudaDllExists =
        fileExists(base + "onnxruntime_providers_cuda.dll") ||
        fileExists(base + "engines/onnx/runtime/onnxruntime_providers_cuda.dll") ||
        fileExists(base + "runtime/onnxruntime_providers_cuda.dll");
    if (cudaDllExists) {
        OrtCUDAProviderOptions cudaOpts{};
        cudaOpts.device_id = 0;
        OrtStatus* stGpu = ort_->SessionOptionsAppendExecutionProvider_CUDA(options, &cudaOpts);
        useGpu_ = (stGpu == nullptr);
        if (stGpu) ort_->ReleaseStatus(stGpu);
    } else {
        useGpu_ = false;
    }
    // CPU 执行器：CUDA 未注册时作为唯一 EP 追加；注册了 CUDA 时仍追加作为后备。
    if (pfnCpuEP_) {
        OrtStatus* stCpu = pfnCpuEP_(options, 0);
        if (stCpu) ort_->ReleaseStatus(stCpu);
    }

    std::wstring detW = toWide(detModelPath_);
    std::wstring recW = toWide(recModelPath_);
    st = ort_->CreateSession(env_, detW.c_str(), options, &detSession_);
    if (st) {
        ort_->ReleaseStatus(st); ort_->ReleaseSessionOptions(options); return false;
    }
    st = ort_->CreateSession(env_, recW.c_str(), options, &recSession_);
    if (st) {
        ort_->ReleaseStatus(st); ort_->ReleaseSessionOptions(options); return false;
    }
    ort_->ReleaseSessionOptions(options);

    // cpuMemInfo_：arenaLimitMb_>0 时已在前面创建（供 CreateAndRegisterAllocator 用，
    // 复用到这里，避免重复建）；==0 时此处新建（旧行为）。
    if (!cpuMemInfo_) {
        st = ort_->CreateMemoryInfo("Cpu", OrtDeviceAllocator, 0, OrtMemTypeDefault, &cpuMemInfo_);
        if (st) { ort_->ReleaseStatus(st); return false; }
    }
    st = ort_->CreateRunOptions(&runOpts_);
    if (st) { ort_->ReleaseStatus(st); return false; }

    running_ = true;
    return true;
}

void OnnxEngine::stop() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (runOpts_) { ort_->ReleaseRunOptions(runOpts_); runOpts_ = nullptr; }
    if (cpuMemInfo_) { ort_->ReleaseMemoryInfo(cpuMemInfo_); cpuMemInfo_ = nullptr; }
    if (recSession_) { ort_->ReleaseSession(recSession_); recSession_ = nullptr; }
    if (detSession_) { ort_->ReleaseSession(detSession_); detSession_ = nullptr; }
    if (env_) { ort_->ReleaseEnv(env_); env_ = nullptr; }
    if (hOrt_) { FreeLibrary(hOrt_); hOrt_ = nullptr; }
    apiBase_ = nullptr;
    ort_ = nullptr;
    pfnCpuEP_ = nullptr;
    useGpu_ = false;
    running_ = false;
}

} // namespace ocr_qf
