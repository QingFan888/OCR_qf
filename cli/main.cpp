// cli/main.cpp
// OCR_qf 命令行工具（ocr_qf_cli.exe）
//
// 独立于 GUI（不链接 EUI-NEO），复用 core / engines 的 OCR + 翻译能力。
//
// 输入来源（四选一，必须提供其一）：
//   --image <file>          PNG/BMP 图片文件（走 OCR）
//   --clipboard-image       系统剪贴板中的图片（走 OCR）
//   --text <string>         直接传入待翻译文本（跳过 OCR）
//   --clipboard-text        系统剪贴板中的文字（跳过 OCR）
//
// 输出：stdout 单行 JSON（见下方「输出字段」）。
//
// 退出码：
//   0  成功
//   1  未分类错误（异常）
//   2  参数/用法错误（缺参数、未知参数、输入来源冲突）
//   4  OCR 引擎启动失败
//   5  OCR 识别失败
//   6  翻译失败（识别/原文成功，但翻译失败；仍输出识别结果）
//   7  输入读取失败（文件不存在 / 剪贴板为空）
//
// 用法示例：
//   ocr_qf_cli.exe --image shot.png --engine tiny
//   ocr_qf_cli.exe --clipboard-image --translate --target-lang en
//   ocr_qf_cli.exe --text "hello world" --backend mymemory --target-lang zh-CN
//   ocr_qf_cli.exe --image shot.png --no-translate
//
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"
#include "core/cli_utils.hpp"

namespace {

const char* kEngineNames[] = {"tiny", "paddle", "ai"};
const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};

// ── 参数解析结果 ──
struct Options {
    std::string configPath;      // --config（默认 exe 目录/config.ini）
    std::string imagePath;       // --image
    bool fromClipboardImage = false;  // --clipboard-image
    std::string textInput;       // --text
    bool fromClipboardText = false;   // --clipboard-text
    int engineIdx = -1;          // --engine（-1 = 用 config）
    int backendIdx = -1;         // --backend（-1 = 用 config）
    std::string sourceLang;      // --source-lang（空 = 用 config）
    std::string targetLang;      // --target-lang（空 = 用 config）
    bool noTranslate = false;    // --no-translate
    bool wantHelp = false;
    bool wantVersion = false;
};

void printHelp() {
    const std::string h =
        "OCR_qf CLI\n"
        "用法: ocr_qf_cli.exe [输入] [选项]\n"
        "\n"
        "输入（四选一，必须提供其一）:\n"
        "  --image <file>        PNG/BMP 图片文件\n"
        "  --clipboard-image     剪贴板中的图片\n"
        "  --text <string>       待翻译文本（跳过 OCR）\n"
        "  --clipboard-text      剪贴板中的文字（跳过 OCR）\n"
        "\n"
        "选项:\n"
        "  --engine <tiny|paddle|ai>   OCR 引擎（默认读 config.ini）\n"
        "  --backend <mymemory|onlineapi|localhttp|llamacpp>  翻译后端\n"
        "  --source-lang <code>        源语言（如 auto / en / zh-CN）\n"
        "  --target-lang <code>        目标语言（如 zh-CN / en）\n"
        "  --no-translate              只做识别/原文，跳过翻译\n"
        "  --config <path>             指定配置文件（默认 exe 目录/config.ini）\n"
        "  --help                      显示本帮助\n"
        "  --version                   显示版本\n"
        "\n"
        "输出: stdout 单行 JSON。退出码 0=成功，2=参数错误，\n"
        "4=引擎启动失败，5=OCR失败，6=翻译失败，7=输入读取失败。\n";
    ocr_qf::cli::print(h);
}

bool parseArgs(int argc, char** argv, Options& opt) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto needValue = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                ocr_qf::cli::print("错误: 参数 " + std::string(name) + " 缺少值\n");
                return std::string();
            }
            return argv[++i];
        };

        if (a == "--help" || a == "-h") { opt.wantHelp = true; }
        else if (a == "--version" || a == "-v") { opt.wantVersion = true; }
        else if (a == "--image") {
            std::string v = needValue("--image");
            if (v.empty()) return false;
            opt.imagePath = v;
        }
        else if (a == "--clipboard-image") { opt.fromClipboardImage = true; }
        else if (a == "--text") {
            std::string v = needValue("--text");
            if (v.empty()) return false;
            opt.textInput = v;
        }
        else if (a == "--clipboard-text") { opt.fromClipboardText = true; }
        else if (a == "--engine") {
            std::string v = needValue("--engine");
            if (v.empty()) return false;
            bool ok = false;
            for (int k = 0; k < 3; ++k) if (v == kEngineNames[k]) { opt.engineIdx = k; ok = true; }
            if (!ok) { ocr_qf::cli::print("错误: 未知引擎 '" + v + "'\n"); return false; }
        }
        else if (a == "--backend") {
            std::string v = needValue("--backend");
            if (v.empty()) return false;
            bool ok = false;
            for (int k = 0; k < 4; ++k) if (v == kBackendNames[k]) { opt.backendIdx = k; ok = true; }
            if (!ok) { ocr_qf::cli::print("错误: 未知翻译后端 '" + v + "'\n"); return false; }
        }
        else if (a == "--source-lang") {
            std::string v = needValue("--source-lang");
            if (v.empty()) return false;
            opt.sourceLang = v;
        }
        else if (a == "--target-lang") {
            std::string v = needValue("--target-lang");
            if (v.empty()) return false;
            opt.targetLang = v;
        }
        else if (a == "--no-translate") { opt.noTranslate = true; }
        else if (a == "--config") {
            std::string v = needValue("--config");
            if (v.empty()) return false;
            opt.configPath = v;
        }
        else {
            ocr_qf::cli::print("错误: 未知参数 '" + a + "'（见 --help）\n");
            return false;
        }
    }
    return true;
}

std::string nowIso() {
    SYSTEMTIME st; GetLocalTime(&st);
    char b[32];
    std::snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

std::string engineName(const ocr_qf::AppConfig& cfg) {
    return kEngineNames[static_cast<int>(cfg.engine)];
}

// 拼接识别块为纯文本（块间换行），与 OcrResult::fullText 一致。
std::string blocksFullText(const std::vector<ocr_qf::OcrBlock>& blocks) {
    std::string s;
    for (const auto& b : blocks) {
        if (!s.empty()) s += "\n";
        s += b.text;
    }
    return s;
}

// 构造 blocks 的 JSON 数组
std::string blocksToJson(const std::vector<ocr_qf::OcrBlock>& blocks) {
    std::string items;
    for (const auto& b : blocks) {
        char num[64];
        std::snprintf(num, sizeof(num), "%.4f", b.confidence);
        char box[128];
        std::snprintf(box, sizeof(box), "[%d,%d,%d,%d]", b.x, b.y, b.w, b.h);
        items += "{"
                 "\"text\":" + ocr_qf::cli::jsonStr(b.text) + ","
                 "\"confidence\":" + num + ","
                 "\"box\":" + box +
                 "}";
        if (&b != &blocks.back()) items += ",";
    }
    return ocr_qf::cli::jsonArr(items);
}

} // namespace

int main(int argc, char** argv) {
    // ── 参数解析 ──
    Options opt;
    if (!parseArgs(argc, argv, opt)) return 2;
    if (opt.wantHelp)  { printHelp(); return 0; }
    if (opt.wantVersion) {
        ocr_qf::cli::printJson("{\"tool\":\"ocr_qf_cli\",\"version\":\"1.0.0\"}");
        return 0;
    }

    // 输入来源校验：必须恰好一个
    const int srcCount = (opt.imagePath.empty() ? 0 : 1)
                       + (opt.fromClipboardImage ? 1 : 0)
                       + (opt.textInput.empty() ? 0 : 1)
                       + (opt.fromClipboardText ? 1 : 0);
    if (srcCount == 0) {
        ocr_qf::cli::print("错误: 缺少输入来源（--image / --clipboard-image / --text / --clipboard-text）\n");
        printHelp();
        return 2;
    }
    if (srcCount > 1) {
        ocr_qf::cli::print("错误: 输入来源只能指定一个（--image / --clipboard-image / --text / --clipboard-text）\n");
        return 2;
    }

    // ── 加载配置 ──
    const std::string base = ocr_qf::cli::exeDir();
    ocr_qf::AppConfig cfg;
    std::string cfgPath = opt.configPath.empty() ? base + "config.ini" : opt.configPath;
    if (!ocr_qf::loadConfig(cfgPath, cfg)) {
        cfg = ocr_qf::defaultConfig();
        // config.ini 缺失时用内置默认路径（相对 exe 目录）
        cfg.tiny_worker = "engines/tiny_worker/worker.py";
        cfg.tiny_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.paddle_exe = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
        cfg.venv_python = "runtime/python/Scripts/python.exe";
    }

    // 内置轻量运行时优先；外部 venv 作为回退（与 GUI loadConfig 一致）。
    const std::string bundledPython = base + "runtime/python/Scripts/python.exe";
    cfg.venv_python = ocr_qf::cli::fileExists(bundledPython)
        ? bundledPython : "E:/Functional/ppocr_venv/Scripts/python.exe";
    cfg.venv_python = ocr_qf::cli::resolvePath(base, cfg.venv_python);
    cfg.tiny_worker = ocr_qf::cli::resolvePath(base, cfg.tiny_worker);
    cfg.tiny_model_dir = ocr_qf::cli::resolvePath(base, cfg.tiny_model_dir);
    cfg.paddle_exe = ocr_qf::cli::resolvePath(base, cfg.paddle_exe);
    cfg.paddle_model_dir = ocr_qf::cli::resolvePath(base, cfg.paddle_model_dir);

    // 命令行覆盖配置
    if (opt.engineIdx >= 0)  cfg.engine = static_cast<ocr_qf::EngineType>(opt.engineIdx);
    if (opt.backendIdx >= 0) cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(opt.backendIdx);
    if (!opt.sourceLang.empty()) cfg.source_lang = opt.sourceLang;
    if (!opt.targetLang.empty()) cfg.target_lang = opt.targetLang;
    if (opt.noTranslate) cfg.enable_translate = false;

    // ── 读取输入 ──
    std::vector<unsigned char> img;
    std::string txt;
    std::string inputDesc;
    const auto tStart = std::chrono::steady_clock::now();

    if (!opt.imagePath.empty()) {
        if (!ocr_qf::cli::readFileBytes(opt.imagePath, img)) {
            ocr_qf::cli::print("错误: 无法读取图片文件 '" + opt.imagePath + "'\n");
            return 7;
        }
        inputDesc = "image:" + opt.imagePath;
    } else if (opt.fromClipboardImage) {
        img = ocr_qf::cli::clipboardBmp();
        if (img.empty()) {
            ocr_qf::cli::print("错误: 剪贴板中无图片 (CF_DIB)\n");
            return 7;
        }
        inputDesc = "clipboard-image";
    } else if (!opt.textInput.empty()) {
        txt = opt.textInput;
        inputDesc = "text";
    } else if (opt.fromClipboardText) {
        txt = ocr_qf::cli::clipboardText();
        if (txt.empty()) {
            ocr_qf::cli::print("错误: 剪贴板中无文字 (CF_UNICODETEXT)\n");
            return 7;
        }
        inputDesc = "clipboard-text";
    }

    const bool isOcrSource = !img.empty();
    const std::string sourceText = isOcrSource ? std::string() : txt;

    // ── OCR（仅图片输入）──
    double engineStartMs = 0.0;
    double ocrMs = 0.0;
    std::vector<ocr_qf::OcrBlock> blocks;
    double confidence = 0.0;
    bool hasConfidence = false;
    std::string fullText;

    if (isOcrSource) {
        auto engine = ocr_qf::createOcrEngine(cfg);
        const auto tEng = std::chrono::steady_clock::now();
        if (!engine->start(cfg)) {
            engine.reset();
            ocr_qf::cli::printJson(
                "{\"ok\":false,\"input\":" + ocr_qf::cli::jsonStr(inputDesc)
                + ",\"error\":\"OCR 引擎启动失败 (" + engineName(cfg)
                + "),\"error_code\":4}");
            return 4;
        }
        engineStartMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tEng).count();

        const auto tOcr = std::chrono::steady_clock::now();
        ocr_qf::OcrResult r = engine->recognize(img);
        ocrMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tOcr).count();
        engine->stop();  // CLI 单次运行即退出，无需常驻

        if (!r.ok) {
            ocr_qf::cli::printJson(
                "{\"ok\":false,\"input\":" + ocr_qf::cli::jsonStr(inputDesc)
                + ",\"error\":\"OCR 失败: " + ocr_qf::cli::jsonEscape(r.error)
                + ",\"error_code\":5}");
            return 5;
        }
        blocks = r.blocks;
        fullText = blocksFullText(blocks);
        if (!blocks.empty()) {
            double sum = 0.0;
            for (const auto& b : blocks) sum += b.confidence;
            confidence = sum / static_cast<double>(blocks.size());
            hasConfidence = true;
        }
    } else {
        fullText = txt;
    }

    // ── 翻译 ──
    double translateMs = 0.0;
    std::string translated;
    bool translationOk = false;
    std::string translationError;

    const bool wantTranslate = cfg.enable_translate && !cfg.target_lang.empty()
                               && !fullText.empty();
    if (wantTranslate) {
        auto tr = ocr_qf::createTranslator(cfg);
        if (tr->start(cfg)) {
            const auto tTr = std::chrono::steady_clock::now();
            ocr_qf::TranslateResult trRes =
                tr->translate(fullText, cfg.source_lang, cfg.target_lang);
            translateMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - tTr).count();
            tr->stop();
            if (trRes.ok) {
                translated = trRes.text;
                translationOk = true;
            } else {
                translationError = trRes.error;
            }
        } else {
            translationError = "翻译器启动失败";
        }
    }

    const auto tEnd = std::chrono::steady_clock::now();
    double totalMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

    // ── 组装输出 JSON ──
    std::string json = "{";
    json += "\"ok\":true,";
    json += "\"input\":" + ocr_qf::cli::jsonStr(inputDesc) + ",";
    json += "\"engine\":" + ocr_qf::cli::jsonStr(engineName(cfg)) + ",";
    json += "\"translate_backend\":" + ocr_qf::cli::jsonStr(kBackendNames[static_cast<int>(cfg.translate_backend)]) + ",";
    json += "\"original_text\":" + ocr_qf::cli::jsonStr(fullText) + ",";
    json += "\"blocks\":" + blocksToJson(blocks) + ",";
    json += "\"has_confidence\":" + std::string(hasConfidence ? "true" : "false") + ",";
    {
        char confNum[32];
        std::snprintf(confNum, sizeof(confNum), "%.4f", confidence);
        json += "\"confidence\":" + std::string(confNum) + ",";
    }
    json += "\"translated_text\":" + ocr_qf::cli::jsonStr(translated) + ",";
    json += "\"translation_ok\":" + std::string(translationOk ? "true" : "false") + ",";
    json += "\"translation_error\":" + ocr_qf::cli::jsonStr(translationError) + ",";
    json += "\"engine_start_ms\":" + std::to_string(engineStartMs) + ",";
    json += "\"ocr_ms\":" + std::to_string(ocrMs) + ",";
    json += "\"translate_ms\":" + std::to_string(translateMs) + ",";
    json += "\"total_ms\":" + std::to_string(totalMs) + ",";
    json += "\"timestamp\":" + ocr_qf::cli::jsonStr(nowIso());
    json += "}";

    ocr_qf::cli::printJson(json);

    // 识别/原文成功但翻译失败：仍输出结果，退出码 6。
    if (wantTranslate && !translationOk) return 6;
    return 0;
}
