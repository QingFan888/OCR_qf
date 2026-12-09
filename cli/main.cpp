// cli/main.cpp
// OCR_qf 命令行工具（ocr_qf_cli.exe）
//
// 独立于 GUI（不链接 EUI-NEO），复用 core/session 门面提供的 OCR + 翻译能力。
// 本文件只负责：参数解析、输入读取、退出码映射；核心逻辑均在 core/session.cpp。
//
// 输入来源（五选一，必须提供其一）：
//   --image <file>          PNG/BMP 图片文件（走 OCR）
//   --clipboard-image       系统剪贴板中的图片（走 OCR）
//   --capture-full          截取整个主屏后识别（2026-12-09，无头抓屏）
//   --capture-window <标题> 截取标题匹配的窗口后识别（子串匹配，取最顶层）
//   --capture-rect x,y,w,h  截取指定屏幕矩形后识别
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
//   8  抓屏失败（2026-12-09 新增：抓屏 API 失败 / 窗口未找到 / 矩形非法）
//      与 7 的区分：7 是「你给我的输入我读不到」，8 是「你要我现场抓，我抓不到」。
//      脚本里想区分「文件路径写错」和「那个窗口已经关了」，必须分开。
//
// 用法示例：
//   ocr_qf_cli.exe --image shot.png --engine onnx
//   ocr_qf_cli.exe --capture-full --engine onnx
//   ocr_qf_cli.exe --capture-window 记事本 --translate --target-lang en
//   ocr_qf_cli.exe --capture-rect 0,0,800,600
//   ocr_qf_cli.exe --clipboard-image --translate --target-lang en
//   ocr_qf_cli.exe --text "hello world" --backend mymemory --target-lang zh-CN
//   ocr_qf_cli.exe --image shot.png --no-translate
//
#include <windows.h>
#include <string>
#include <vector>

#include "config/app_config.hpp"   // kAppVersion：版本号单一来源（P2-MAINT5）
#include "core/screen_grab/screen_grab.hpp"   // 无头抓屏（2026-12-09）
#include "core/session.hpp"

namespace {

// ── 参数解析结果 ──
struct Options {
    std::string configPath;      // --config（默认 exe 目录/config.ini）
    std::string imagePath;       // --image
    bool fromClipboardImage = false;  // --clipboard-image
    // ── 抓屏输入（2026-12-09，无头抓屏）──
    // captureSource：0=未指定，1=full，2=window，3=rect。
    // 用整数而非枚举：与 Options 的既有风格一致（engineIdx/backendIdx 也是 int），
    // 且 srcCount 的互斥校验只需判断 != 0。
    int captureSource = 0;
    std::string captureWindowTitle;   // captureSource==2 时的标题
    int captureX = 0, captureY = 0, captureW = 0, captureH = 0;   // captureSource==3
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
        "输入（五选一，必须提供其一）:\n"
        "  --image <file>        PNG/BMP 图片文件\n"
        "  --clipboard-image     剪贴板中的图片\n"
        "  --capture-full        截取整个主屏后识别\n"
        "  --capture-window <t>  截取标题匹配的窗口（子串匹配，取最顶层）\n"
        "  --capture-rect X,Y,W,H  截取指定屏幕矩形\n"
        "  --text <string>       待翻译文本（跳过 OCR）\n"
        "  --clipboard-text      剪贴板中的文字（跳过 OCR）\n"
        "\n"
        "选项:\n"
        "  --engine <ai|onnx>   OCR 引擎（默认读 config.ini）\n"
        "  --backend <mymemory|onlineapi|localhttp|llamacpp>  翻译后端\n"
        "  --source-lang <code>        源语言（如 auto / en / zh-CN）\n"
        "  --target-lang <code>        目标语言（如 zh-CN / en）\n"
        "  --no-translate              只做识别/原文，跳过翻译\n"
        "  --config <path>             指定配置文件（默认 exe 目录/config.ini）\n"
        "  --help                      显示本帮助\n"
        "  --version                   显示版本\n"
        "\n"
        "输出: stdout 单行 JSON。退出码 0=成功，2=参数错误，\n"
        "4=引擎启动失败，5=OCR失败，6=翻译失败，7=输入读取失败，8=抓屏失败。\n";
    ocr_qf::cli::print(h);
}

// 解析 --capture-rect 的 "X,Y,W,H"（四个逗号分隔整数）。
// 非法格式返回 false（调用方报退出码 2）。
// 为什么不用 atoi 逐个读：atoi 对 "abc" 返回 0、对 "12abc" 返回 12，
// 都会静默产生错误坐标。这里要求四个字段都是纯整数（可选负号），
// 且恰好 4 个——格式错误立刻报错，不猜用户意图。
bool parseRect(const std::string& s, int& x, int& y, int& w, int& h) {
    int vals[4] = {};
    int field = 0;
    size_t i = 0;
    while (i <= s.size() && field < 4) {
        // 跳过前导空白
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        // 取符号 + 数字
        bool neg = false;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) { neg = (s[i] == '-'); ++i; }
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
        long long v = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (s[i] - '0');
            if (v > 2147483647LL) return false;   // 溢出保护
            ++i;
        }
        vals[field++] = static_cast<int>(neg ? -v : v);
        // 字段分隔符：最后一个字段后必须是串尾
        if (field == 4) {
            if (i != s.size()) return false;   // 尾部有垃圾
            break;
        }
        if (i >= s.size() || s[i] != ',') return false;
        ++i;
    }
    if (field != 4) return false;
    x = vals[0]; y = vals[1]; w = vals[2]; h = vals[3];
    return true;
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
        // ── 抓屏输入（2026-12-09，无头抓屏）──
        else if (a == "--capture-full") { opt.captureSource = 1; }
        else if (a == "--capture-window") {
            std::string v = needValue("--capture-window");
            if (v.empty()) return false;
            opt.captureSource = 2;
            opt.captureWindowTitle = v;
        }
        else if (a == "--capture-rect") {
            std::string v = needValue("--capture-rect");
            if (v.empty()) return false;
            int x, y, w, h;
            if (!parseRect(v, x, y, w, h)) {
                ocr_qf::cli::print("错误: --capture-rect 格式应为 X,Y,W,H（四个整数），"
                                   "收到 '" + v + "'\n");
                return false;
            }
            opt.captureSource = 3;
            opt.captureX = x; opt.captureY = y; opt.captureW = w; opt.captureH = h;
        }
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

    // 输入来源校验：必须恰好一个（五类，2026-12-09 加入抓屏三类）
    const int srcCount = (opt.imagePath.empty() ? 0 : 1)
                       + (opt.fromClipboardImage ? 1 : 0)
                       + (opt.captureSource != 0 ? 1 : 0)
                       + (opt.textInput.empty() ? 0 : 1)
                       + (opt.fromClipboardText ? 1 : 0);
    if (srcCount == 0) {
        ocr_qf::cli::print("错误: 缺少输入来源（--image / --clipboard-image / "
                           "--capture-full / --capture-window / --capture-rect / "
                           "--text / --clipboard-text）\n");
        printHelp();
        return 2;
    }
    if (srcCount > 1) {
        ocr_qf::cli::print("错误: 输入来源只能指定一个（--image / --clipboard-image / "
                           "--capture-full / --capture-window / --capture-rect / "
                           "--text / --clipboard-text）\n");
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
    } else if (opt.captureSource != 0) {
        // ── 无头抓屏（2026-12-09）──
        ocr_qf::grab::Request req;
        switch (opt.captureSource) {
        case 1: req.source = ocr_qf::grab::Source::Full;  inputDesc = "capture:full"; break;
        case 2: req.source = ocr_qf::grab::Source::Window;
                req.windowTitle = opt.captureWindowTitle;
                inputDesc = "capture:window:" + opt.captureWindowTitle; break;
        case 3: req.source = ocr_qf::grab::Source::Rect;
                req.x = opt.captureX; req.y = opt.captureY;
                req.w = opt.captureW; req.h = opt.captureH;
                inputDesc = "capture:rect:" + std::to_string(opt.captureX) + ","
                          + std::to_string(opt.captureY) + ","
                          + std::to_string(opt.captureW) + ","
                          + std::to_string(opt.captureH); break;
        default: break;
        }
        const ocr_qf::grab::Shot shot = ocr_qf::grab::grabScreenRegion(req);
        if (!shot.ok) {
            // 抓屏失败 → 退出码 8（与 7「输入读取失败」区分，见文件头说明）
            ocr_qf::cli::print("错误: 抓屏失败: " + shot.error + "\n");
            return 8;
        }
        img = shot.bmp;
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
