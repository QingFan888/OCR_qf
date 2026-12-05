// core/session.cpp
// 共享会话门面：把 CLI / HTTP / DLL 三处重复的
// 「配置加载 → 建引擎 → OCR → 翻译 → JSON 序列化」收敛到此文件。
//
// 设计要点：
//   1. 门面函数（runOcr / runTranslate / runOcrAndTranslate）一次性创建并释放
//      引擎，供 CLI 使用（CLI 单次运行即退出）。
//   2. OcrSession 常驻类懒加载引擎并复用，供 HTTP / DLL 使用（避免每次请求
//      重启引擎），内部互斥串行化，线程安全。
//   3. toJson 是唯一 JSON 出口，字段顺序与原 CLI 完全一致；失败时输出精简
//      错误 JSON（ok:false + error + error_code）。
#include "core/session.hpp"

#include <chrono>

namespace ocr_qf {

namespace {

using Clock = std::chrono::steady_clock;

// 计算从 t0 到现在的毫秒数（double，保留小数）
double msSince(const Clock::time_point& t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// 从识别块计算平均置信度，填入结果结构
void fillConfidence(SessionResult& r) {
    r.has_confidence = !r.blocks.empty();
    if (!r.has_confidence) return;
    double sum = 0.0;
    for (const auto& b : r.blocks) sum += b.confidence;
    r.confidence = sum / static_cast<double>(r.blocks.size());
}

// 判断是否需要执行翻译：与 CLI 原逻辑一致
//（配置开启 + 目标语言非空 + 原文非空）
bool wantTranslate(const AppConfig& cfg, const std::string& text) {
    return cfg.enable_translate && !cfg.target_lang.empty() && !text.empty();
}

} // namespace

// ════════════════════ 配置加载 ════════════════════

AppConfig loadRuntimeConfig(const std::string& baseDir, const std::string& configPath) {
    AppConfig cfg;
    const std::string path = configPath.empty() ? baseDir + "config.ini" : configPath;
    if (!loadConfig(path, cfg)) {
        cfg = defaultConfig();
        // config.ini 缺失时用内置默认路径（相对 baseDir）
        cfg.tiny_worker = "engines/tiny_worker/worker.py";
        cfg.tiny_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.paddle_exe = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
        cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.onnx_runtime = "";
        cfg.venv_python = "runtime/python/Scripts/python.exe";
    }

    // 内置轻量运行时优先；外部 venv 回退（与 GUI / CLI 一致）
    const std::string bundledPython = baseDir + "runtime/python/Scripts/python.exe";
    cfg.venv_python = cli::fileExists(bundledPython)
        ? bundledPython : "E:/Functional/ppocr_venv/Scripts/python.exe";
    cfg.venv_python = cli::resolvePath(baseDir, cfg.venv_python);
    cfg.tiny_worker = cli::resolvePath(baseDir, cfg.tiny_worker);
    cfg.tiny_model_dir = cli::resolvePath(baseDir, cfg.tiny_model_dir);
    cfg.paddle_exe = cli::resolvePath(baseDir, cfg.paddle_exe);
    cfg.paddle_model_dir = cli::resolvePath(baseDir, cfg.paddle_model_dir);
    // onnx 路径缺失（config.ini 未配置）时给默认值，保证 --engine onnx 开箱可用
    if (cfg.onnx_model_dir.empty()) cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";
    cfg.onnx_model_dir = cli::resolvePath(baseDir, cfg.onnx_model_dir);
    cfg.onnx_runtime = cli::resolvePath(baseDir, cfg.onnx_runtime);
    return cfg;
}

// ════════════════════ JSON 序列化 ════════════════════

std::string blocksToJson(const std::vector<OcrBlock>& blocks) {
    std::string items;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& b = blocks[i];
        char num[64], box[128];
        std::snprintf(num, sizeof(num), "%.4f", b.confidence);
        std::snprintf(box, sizeof(box), "[%d,%d,%d,%d]", b.x, b.y, b.w, b.h);
        items += "{"
                 "\"text\":" + cli::jsonStr(b.text) + ","
                 "\"confidence\":" + num + ","
                 "\"box\":" + box +
                 "}";
        if (i + 1 < blocks.size()) items += ",";
    }
    return cli::jsonArr(items);
}

std::string toTranslateJson(const SessionResult& r) {
    // 翻译失败时保持原契约：仍输出完整字段（原 HTTP / DLL 在失败时
    // 直接返回错误 JSON，这里由调用方据 ok 决定是否改用 toJson 的错误输出）
    std::string j = "{";
    j += "\"ok\":" + std::string(r.ok ? "true" : "false") + ",";
    j += "\"backend\":" + cli::jsonStr(r.translate_backend) + ",";
    j += "\"original_text\":" + cli::jsonStr(r.original_text) + ",";
    j += "\"translated_text\":" + cli::jsonStr(r.translated_text) + ",";
    j += "\"source_lang\":" + cli::jsonStr(r.source_lang) + ",";
    j += "\"target_lang\":" + cli::jsonStr(r.target_lang) + ",";
    j += "\"translate_ms\":" + std::to_string(r.translate_ms);
    j += "}";
    return j;
}

std::string toJson(const SessionResult& r) {
    // 失败路径：精简错误 JSON（与原 CLI 错误输出字段一致，修正其缺失的引号）
    if (!r.ok) {
        return "{\"ok\":false,\"input\":" + cli::jsonStr(r.input)
             + ",\"error\":" + cli::jsonStr(r.error)
             + ",\"error_code\":" + std::to_string(r.error_code) + "}";
    }

    // 成功路径：完整字段，顺序与原 CLI 一致
    std::string j = "{";
    j += "\"ok\":true,";
    j += "\"input\":" + cli::jsonStr(r.input) + ",";
    j += "\"engine\":" + cli::jsonStr(r.engine) + ",";
    j += "\"translate_backend\":" + cli::jsonStr(r.translate_backend) + ",";
    j += "\"original_text\":" + cli::jsonStr(r.original_text) + ",";
    j += "\"blocks\":" + blocksToJson(r.blocks) + ",";
    j += "\"has_confidence\":" + std::string(r.has_confidence ? "true" : "false") + ",";
    char confNum[32];
    std::snprintf(confNum, sizeof(confNum), "%.4f", r.confidence);
    j += "\"confidence\":" + std::string(confNum) + ",";
    j += "\"translated_text\":" + cli::jsonStr(r.translated_text) + ",";
    j += "\"translation_ok\":" + std::string(r.translation_ok ? "true" : "false") + ",";
    j += "\"translation_error\":" + cli::jsonStr(r.translation_error) + ",";
    j += "\"engine_start_ms\":" + std::to_string(r.engine_start_ms) + ",";
    j += "\"ocr_ms\":" + std::to_string(r.ocr_ms) + ",";
    j += "\"translate_ms\":" + std::to_string(r.translate_ms) + ",";
    j += "\"total_ms\":" + std::to_string(r.total_ms) + ",";
    j += "\"timestamp\":" + cli::jsonStr(r.timestamp);
    j += "}";
    return j;
}

// ════════════════════ 一次性门面（CLI 用）════════════════════

SessionResult runOcr(const AppConfig& cfg, const std::vector<unsigned char>& img) {
    SessionResult r;
    r.input = "image";
    r.engine = engineName(cfg);
    r.translate_backend = backendName(cfg);
    r.timestamp = nowIso();

    const auto t0 = Clock::now();
    auto engine = createOcrEngine(cfg);
    const auto tEng = Clock::now();
    if (!engine->start(cfg)) {
        r.error = "OCR 引擎启动失败 (" + r.engine + ")";
        r.error_code = 4;
        r.total_ms = msSince(t0);
        return r;
    }
    r.engine_start_ms = msSince(tEng);

    const auto tOcr = Clock::now();
    OcrResult res = engine->recognize(img);
    r.ocr_ms = msSince(tOcr);
    engine->stop();

    if (!res.ok) {
        r.error = "OCR 失败: " + res.error;
        r.error_code = 5;
        r.total_ms = msSince(t0);
        return r;
    }
    r.blocks = res.blocks;
    r.original_text = res.fullText();
    fillConfidence(r);
    r.ok = true;
    r.total_ms = msSince(t0);
    return r;
}

SessionResult runTranslate(const AppConfig& cfg, const std::string& text, bool doTranslate) {
    SessionResult r;
    r.input = "text";
    r.engine = engineName(cfg);
    r.translate_backend = backendName(cfg);
    r.original_text = text;
    r.timestamp = nowIso();

    // 未要求翻译：只返回原文，与原 CLI 的 --no-translate / 配置关闭行为一致
    if (!doTranslate || !wantTranslate(cfg, text)) {
        r.ok = true;
        return r;
    }

    const auto t0 = Clock::now();
    auto tr = createTranslator(cfg);
    if (!tr->start(cfg)) {
        r.translation_error = "翻译器启动失败";
        r.error_code = 6;
        r.ok = true;
        r.total_ms = msSince(t0);
        return r;
    }
    const auto tTr = Clock::now();
    TranslateResult res = tr->translate(text, cfg.source_lang, cfg.target_lang);
    r.translate_ms = msSince(tTr);
    tr->stop();

    if (!res.ok) {
        // 翻译失败但原文仍有效：保持 ok=true + 完整字段（与原 CLI 一致），
        // 错误记入 translation_error，退出码由调用方据 translation_ok 判 6。
        r.translation_error = res.error;
        r.error_code = 6;
        r.ok = true;
        r.total_ms = msSince(t0);
        return r;
    }
    r.translated_text = res.text;
    r.translation_ok = true;
    r.ok = true;
    r.total_ms = msSince(t0);
    return r;
}

SessionResult runOcrAndTranslate(const AppConfig& cfg,
                                 const std::vector<unsigned char>& img,
                                 bool doTranslate) {
    SessionResult r = runOcr(cfg, img);
    if (!r.ok) return r;

    // 是否翻译由调用方显式控制（CLI 传 wantTranslate），且仍需满足配置条件
    if (doTranslate && wantTranslate(cfg, r.original_text)) {
        auto tr = createTranslator(cfg);
        if (!tr->start(cfg)) {
            r.translation_error = "翻译器启动失败";
        } else {
            const auto tTr = Clock::now();
            TranslateResult trRes = tr->translate(
                r.original_text, cfg.source_lang, cfg.target_lang);
            r.translate_ms = msSince(tTr);
            tr->stop();
            if (trRes.ok) {
                r.translated_text = trRes.text;
                r.translation_ok = true;
            } else {
                r.translation_error = trRes.error;
            }
        }
        // 重新计算总耗时（含翻译）
        r.total_ms += r.translate_ms;
    }
    return r;
}

// ════════════════════ 常驻会话（HTTP / DLL 用）════════════════════

void OcrSession::setConfig(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lk(mtx_);
    cfg_ = cfg;
}

bool OcrSession::ensureEngine() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!engine_) engine_ = createOcrEngine(cfg_);
    if (!engine_) return false;
    return engine_->start(cfg_);
}

bool OcrSession::ensureTranslator() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!translator_) translator_ = createTranslator(cfg_);
    if (!translator_) return false;
    return translator_->start(cfg_);
}

SessionResult OcrSession::recognize(const std::vector<unsigned char>& img) {
    SessionResult r;
    r.input = "image";
    // 读配置快照（配置本身在 setConfig 时加锁写入，这里只读引用不再改）
    r.engine = engineName(cfg_);
    r.translate_backend = backendName(cfg_);
    r.timestamp = nowIso();

    const auto t0 = Clock::now();
    {
        // 整个识别过程串行化，保护常驻引擎不被并发访问
        std::lock_guard<std::mutex> lk(mtx_);
        if (!engine_) engine_ = createOcrEngine(cfg_);
        if (!engine_ || !engine_->start(cfg_)) {
            r.error = "OCR 引擎启动失败 (" + r.engine + ")";
            r.error_code = 4;
            r.total_ms = msSince(t0);
            return r;
        }
        const auto tOcr = Clock::now();
        OcrResult res = engine_->recognize(img);
        r.ocr_ms = msSince(tOcr);
        if (!res.ok) {
            r.error = "OCR 失败: " + res.error;
            r.error_code = 5;
            r.total_ms = msSince(t0);
            return r;
        }
        r.blocks = res.blocks;
        r.original_text = res.fullText();
        fillConfidence(r);
    }
    r.ok = true;
    r.total_ms = msSince(t0);
    return r;
}

SessionResult OcrSession::translate(const std::string& text,
                                    const std::string& src,
                                    const std::string& tgt) {
    SessionResult r;
    r.input = "text";
    r.engine = engineName(cfg_);
    r.translate_backend = backendName(cfg_);
    r.original_text = text;
    r.timestamp = nowIso();

    const auto t0 = Clock::now();
    {
        std::lock_guard<std::mutex> lk(mtx_);
        // src / tgt 覆盖只影响本次调用，写入 cfg_ 后翻译完成后还原
        //（cfg_ 为会话级配置，不能被单次请求永久污染）
        const std::string oldSrc = cfg_.source_lang;
        const std::string oldTgt = cfg_.target_lang;
        if (!src.empty()) cfg_.source_lang = src;
        if (!tgt.empty()) cfg_.target_lang = tgt;

        if (!translator_) translator_ = createTranslator(cfg_);
        if (!translator_ || !translator_->start(cfg_)) {
            cfg_.source_lang = oldSrc;
            cfg_.target_lang = oldTgt;
            r.error = "翻译器启动失败";
            r.error_code = 6;
            r.total_ms = msSince(t0);
            return r;
        }
        const auto tTr = Clock::now();
        TranslateResult res = translator_->translate(
            text, cfg_.source_lang, cfg_.target_lang);
        r.translate_ms = msSince(tTr);
        cfg_.source_lang = oldSrc;
        cfg_.target_lang = oldTgt;
        if (!res.ok) {
            r.error = res.error;
            r.error_code = 6;
            r.total_ms = msSince(t0);
            return r;
        }
        r.translated_text = res.text;
        r.translation_ok = true;
    }
    r.ok = true;
    r.total_ms = msSince(t0);
    return r;
}

void OcrSession::shutdown() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (engine_) {
        engine_->stop();
        engine_.reset();
    }
    if (translator_) {
        translator_->stop();
        translator_.reset();
    }
}

} // namespace ocr_qf
