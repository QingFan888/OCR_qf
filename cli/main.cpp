// cli/main.cpp
// OCR_qf 命令行工具（ocr_qf_cli.exe）
//
// 独立于 GUI（不链接 EUI-NEO），复用 core/session 门面提供的 OCR + 翻译能力。
// 本文件只负责：参数解析、输入读取、退出码映射；核心逻辑均在 core/session.cpp。
//
// 输入来源（四选一，必须提供其一）：
//   --image <file>          PNG/BMP 图片文件（走 OCR）
//   --clipboard-image       系统剪贴板中的图片（走 OCR）
//   --text <string>         直接传入待翻译文本（跳过 OCR）
//   --clipboard-text        系统剪贴板中的文字（跳过 OCR）
//
// 输出：stdout 单行 JSON（见 core/session.cpp 的 toJson）。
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
#include <string>
#include <vector>

#include "config/app_config.hpp"   // kAppVersion：版本号单一来源（P2-MAINT5）
#include "core/session.hpp"

namespace {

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
        "  --engine <tiny|paddle|ai|onnx>   OCR 引擎（默认读 config.ini）\n"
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
            // 上界由 kEngineNames 推导，避免增删枚举时硬编码上界失配
            //（HTTP 侧曾因写死 k < 3 漏掉 onnx，2026-12-08 修复）。
            bool ok = false;
            constexpr int kEngineCount = static_cast<int>(sizeof(ocr_qf::kEngineNames) / sizeof(ocr_qf::kEngineNames[0]));
            for (int k = 0; k < kEngineCount; ++k)
                if (v == ocr_qf::kEngineNames[k]) { opt.engineIdx = k; ok = true; }
            if (!ok) { ocr_qf::cli::print("错误: 未知引擎 '" + v + "'\n"); return false; }
        }
        else if (a == "--backend") {
            std::string v = needValue("--backend");
            if (v.empty()) return false;
            bool ok = false;
            constexpr int kBackendCount = static_cast<int>(sizeof(ocr_qf::kBackendNames) / sizeof(ocr_qf::kBackendNames[0]));
            for (int k = 0; k < kBackendCount; ++k)
                if (v == ocr_qf::kBackendNames[k]) { opt.backendIdx = k; ok = true; }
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

// 把门面返回的 input 占位替换为实际输入来源描述
void setInput(ocr_qf::SessionResult& r, const std::string& desc) {
    r.input = desc;
}

} // namespace

int main(int argc, char** argv) {
    // ── 参数解析 ──
    Options opt;
    if (!parseArgs(argc, argv, opt)) return 2;
    if (opt.wantHelp)  { printHelp(); return 0; }
    if (opt.wantVersion) {
        // 版本号引用 kAppVersion（config/app_config.hpp），与 GUI 水印同源
        ocr_qf::cli::printJson("{\"tool\":\"ocr_qf_cli\",\"version\":\""
            + std::string(ocr_qf::kAppVersion) + "\"}");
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

    // ── 配置（统一由门面加载，再做命令行覆盖）──
    const std::string base = ocr_qf::cli::exeDir();
    ocr_qf::AppConfig cfg = ocr_qf::loadRuntimeConfig(base, opt.configPath);
    if (opt.engineIdx >= 0)  cfg.engine = static_cast<ocr_qf::EngineType>(opt.engineIdx);
    if (opt.backendIdx >= 0) cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(opt.backendIdx);
    if (!opt.sourceLang.empty()) cfg.source_lang = opt.sourceLang;
    if (!opt.targetLang.empty()) cfg.target_lang = opt.targetLang;
    if (opt.noTranslate) cfg.enable_translate = false;

    // ── 读取输入 ──
    std::vector<unsigned char> img;
    std::string txt;
    std::string inputDesc;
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

    // ── 调用门面 ──
    ocr_qf::SessionResult r;
    const bool wantTr = cfg.enable_translate && !cfg.target_lang.empty();
    if (isOcrSource) {
        r = ocr_qf::runOcrAndTranslate(cfg, img, wantTr);
    } else {
        r = ocr_qf::runTranslate(cfg, txt, wantTr);
    }
    setInput(r, inputDesc);

    // 失败路径（引擎启动 4 / OCR 5 / 翻译 6）：由门面填入 error_code
    if (!r.ok) {
        ocr_qf::cli::printJson(ocr_qf::toJson(r));
        // 翻译失败但结果仍完整时，门面 ok=true（见下方）；此处仅处理硬失败
        return r.error_code == 4 ? 4 : (r.error_code == 5 ? 5 : r.error_code);
    }

    ocr_qf::cli::printJson(ocr_qf::toJson(r));

    // 识别/原文成功但翻译失败：仍输出结果，退出码 6
    // runTranslate 翻译失败时 ok=false + error_code=6；runOcrAndTranslate
    // 翻译失败时 ok=true 但 translation_ok=false，统一在此判断。
    if (wantTr && !r.translation_ok) return 6;
    return 0;
}
