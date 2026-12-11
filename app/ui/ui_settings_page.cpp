// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.cpp — 设置页渲染实现（2026-12-11 桌面端改版）。
// 声明见 ui_settings_page.hpp。
//
// 改版依据：联网调研的主流设置页设计（Windows 11 Fluent / macOS / iOS 分组表 /
// Material 3），经用户确认的桌面端原型（左侧分类导航 + 顶部搜索 + 右侧分组
// 行式列表）。结构：
//   · 左侧导航栏（5 分类：外观与界面 / 识别引擎 / AI 识别 / 识别后行为 /
//     高级与数据），窄屏（<720px）收窄为图标栏；
//   · 导航栏顶部搜索框：按关键字过滤当前分类的行（行 data-k 关键字匹配），
//     无匹配时显示「没有匹配的设置项」；
//   · 右侧内容区：页标题 + 副标题 +「自动保存」徽标，下接分组行式列表
//     （groupLabel 分组小标题 + settingRow 行「标题/说明在左、控件在右」）。
//
// 旧版为「4 张大卡片流」，现重组为 5 分类；所有设置项的写回逻辑
// （mutateConfigNow/Defer、clamp 钳制、跨帧回调安全）与旧版完全一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_settings_page.hpp"
#include "app/ui/ui_flow.hpp"     // restartApp / exitApp（高级分类的操作行）
#include "app/ui/ui_theme.hpp"    // 主题系统（外观分类的主题切换）
#include "config/app_config.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include <windows.h>
#include <shellapi.h>   // ShellExecuteA（打开配置文件所在目录）

namespace app {

// ═══════════════════════════════════════════════════════════════════════════
// 分类元数据与导航图标（Font Awesome 7 Free-Solid 码点，项目图标字体）
// ═══════════════════════════════════════════════════════════════════════════
namespace {

// 导航图标码点（FA7 Free Solid）：
//   外观 0xF042D 调色板 / 引擎 0xF2DB 芯片 / AI 0xF0E8 星芒 /
//   行为 0xF0C5 复制 / 高级 0xF0AD 滑块组。
// 注：FA 码点超出 BMP 时用 UTF-16 代理对，core::dsl::utf8 已处理；
// 若个别码点字体缺字形，回落用项目已验证的码点（见注释）。
// ⚠ 图标码点必须在 Font Awesome 7 Free-Solid-900 的 cmap 中真实存在，否则渲染为空白。
// 此前用 0xF042D（palette）经字体 cmap 校验**不在字符映射内** → 图标消失，
// 故改用 0xF53F（palette-swatches，调色板色卡，语义最贴近「外观/主题」，已验证码点存在）。
constexpr unsigned int kIconAppearance = 0xF53F; // palette-swatches（调色板色卡）
constexpr unsigned int kIconEngine     = 0xF2DB;  // microchip（芯片）
constexpr unsigned int kIconAi         = 0xF0E8;  // wand-magic-sparkles（AI 星芒）
constexpr unsigned int kIconBehavior   = 0xF0C5;  // copy（复制，项目已验证）
constexpr unsigned int kIconAdvanced   = 0xF0AD;  // sliders（滑块组）
// 操作行图标（项目已验证码点）
constexpr unsigned int kIconFolderOpen = 0xF07C;  // folder-open（打开目录）
constexpr unsigned int kIconRestart    = 0xF021;  // arrow-rotate（重启，项目已验证）
constexpr unsigned int kIconExit       = 0xF2F5;  // power-off（退出，项目已验证）
constexpr unsigned int kIconReset      = 0xF2EA;  // trash（恢复默认/清空）
constexpr unsigned int kIconInfo       = 0xF05A;  // circle-info（关于）

// 搜索行关键字：每行的 data-k（空格分隔），与原型一致。
// 匹配规则：查询串（去空格、转小写）是任一关键字的子串即命中。
struct RowKeywords {
    const char* rowId;      // 行元素 ID（与渲染时一致）
    const char* keywords;   // 空格分隔的关键字串
};

const SettingsCatMeta kSettingsCats[static_cast<int>(SettingsCat::Count)] = {
    { kIconAppearance, "外观与界面", "外观与界面", "主题、字号与窗口行为" },
    { kIconEngine,     "识别引擎",   "识别引擎",   "模型路径与 onnx 检测/识别优化" },
    { kIconAi,         "AI 识别",    "AI 识别",    "视觉模型接入与低置信块复核" },
    { kIconBehavior,   "识别后行为", "识别后行为", "自动复制与复制成功提示" },
    { kIconAdvanced,   "高级与数据", "高级与数据", "配置目录、重启、恢复默认与关于" },
};

} // namespace

const SettingsCatMeta& settingsCatMeta(int idx) {
    if (idx < 0 || idx >= static_cast<int>(SettingsCat::Count))
        return kSettingsCats[0];
    return kSettingsCats[idx];
}

// ═══════════════════════════════════════════════════════════════════════════
// 行渲染辅助：搜索过滤 + 关键字登记
// ═══════════════════════════════════════════════════════════════════════════
namespace {

// 把查询串归一化：去首尾空格、转小写（英文关键字不区分大小写）。
// 中文无大小写，tolower 对多字节 UTF-8 无副作用（逐字节 <128 才转换）。
std::string normalizeQuery(const std::string& q) {
    std::string r;
    r.reserve(q.size());
    for (char c : q) {
        if (c == ' ' || c == '\t') continue;   // 去空格（关键字本身以空格分隔）
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        r.push_back(c);
        if (r.size() >= 64) break;             // 防御：超长查询截断
    }
    return r;
}

// 关键字是否命中：keywords 是空格分隔串，任一 token 包含查询子串即命中。
// 查询为空 → 恒命中（不过滤）。
bool keywordMatch(const char* keywords, const std::string& q) {
    if (q.empty()) return true;
    if (!keywords) return false;
    const std::string kw(keywords);
    std::size_t pos = 0;
    while (pos <= kw.size()) {
        std::size_t sp = kw.find(' ', pos);
        std::string token = kw.substr(pos, sp == std::string::npos ? std::string::npos : sp - pos);
        if (!token.empty() && token.find(q) != std::string::npos) return true;
        if (sp == std::string::npos) break;
        pos = sp + 1;
    }
    return false;
}

// 行渲染上下文：搜索过滤状态 + tipZ 计数器 + live 引用。
struct RowCtx {
    AppState& live;
    int& tipZ;
    std::string q;   // 归一化查询（空 = 不过滤）
    bool anyMatch = false;  // 本分类是否有命中行（无则显示空态提示）
};

} // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 各分类面板渲染（行式列表）。每个面板函数内部：
//   · 按 groupLabel 分组；
//   · 每行先查 keywordMatch，未命中跳过（不渲染、不占位）；
//   · 命中行渲染后置 ctx.anyMatch = true。
// 行 ID 与旧版保持一致（retained-mode 跨帧识别；同一行在搜索过滤下
// 消失/重现由 retained-mode 自动处理）。
// ═══════════════════════════════════════════════════════════════════════════
namespace {

// ── 外观与界面 ──
// 注：本面板所有行都只读 rs.cfg（快照），写回走 mutateConfigNow/Defer，
// 不直接读 live 字段，故 live 参数保留签名一致性但不使用。
void renderAppearancePanel(eui::Ui& ui, const RenderState& rs, AppState& /*live*/,
                           const widgets::Style& style, float rowW, RowCtx& ctx) {
    const auto& th = style.th;

    widgets::groupLabel(ui, "grp_appearance_theme", "主题", style);

    // 行：界面主题（分段控件，6 主题）
    if (keywordMatch("theme 主题 配色 蓝色 绿色 紫色 橙色 红色 深色 外观", ctx.q)) {
        ctx.anyMatch = true;
        // 当前主题反查显示下标（非法值回落 Blue）
        UiThemeName curTheme = UiThemeName::Blue;
        if (!uiThemeNameFromStr(rs.cfg.ui_theme, curTheme))
            curTheme = UiThemeName::Blue;
        int nameCount = 0;
        const char* const* names = uiThemeDisplayNames(nameCount);
        int selIdx = static_cast<int>(curTheme);
        std::vector<std::string> items;
        items.reserve(nameCount);
        for (int i = 0; i < nameCount; ++i) items.emplace_back(names[i]);

        widgets::settingRow(ui, "row_theme", "界面主题", "整体配色方案，切换后立即生效",
            style, rowW, true,
            [&](eui::Ui& ui2, float ctrlW) {
                auto seg = components::segmented(ui2, "seg_theme");
                // 分段控件宽度：控件区尽量宽（主题名 6 个，需要空间）
                seg.items(items).selected(selIdx)
                   .size(std::max(240.0f, ctrlW), 34.0f)
                   .fontSize(widgets::scaledFont(style.fs, 11.0f)).theme(th);
                // 2026-12-11 UI 审查修复：SDK 深色主题选中项文字默认是
                // (0.96,0.98,1.0) 偏蓝白，与未选中项的灰白文字色相不统一，
                // 「白」不够干净。现覆盖 selectedText 为纯白，选中态更醒目。
                {
                    components::SegmentedStyle ss(th);
                    ss.selectedText = components::theme::color(1.0f, 1.0f, 1.0f, 1.0f);
                    seg.style(ss);
                }
                seg.onChange([](int i) {
                    if (i < 0 || i >= static_cast<int>(UiThemeName::Count)) return;
                    app::mutateConfigNow([i](AppState& st) {
                        st.cfg.ui_theme = uiThemeNameToStr(static_cast<UiThemeName>(i));
                    });
                });
                seg.build();
            });
    }

    widgets::groupLabel(ui, "grp_appearance_display", "显示与窗口", style);

    // 行：界面字号（滑块 + chip）
    if (keywordMatch("字号 字体 大小 slider font 界面文字", ctx.q)) {
        ctx.anyMatch = true;
        widgets::sliderRow(ui, "row_fontsize", "界面字号", "应用于全界面文本，拖动实时预览",
            rs.cfg.font_size, ocr_qf::kClampFontSizeMin, ocr_qf::kClampFontSizeMax, 1.0f, "px",
            [](float val) {
                app::mutateConfigDefer([val](AppState& st) {
                    st.cfg.font_size = ocr_qf::clampFontSize(val);
                });
            },
            style, rowW, true);
    }

    // 行：关闭时最小化到托盘（开关）
    if (keywordMatch("托盘 最小化 关闭 驻留 tray 系统托盘", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_tray_on_close", "关闭时最小化到系统托盘",
            "点 X 缩进托盘驻留，托盘右键「退出」才退出（下次启动生效）",
            rs.cfg.tray_on_close,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.tray_on_close = v;
                });
            },
            style, rowW, true);
    }
}

// ── 识别引擎 ──
void renderEnginePanel(eui::Ui& ui, const RenderState& rs, AppState& live,
                       const widgets::Style& style, float rowW, RowCtx& ctx) {
    const bool anyEngine = engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx);
    if (!anyEngine) {
        // 无可用引擎：提示文字（与旧版「空卡片」语义一致，但更明确）
        ui.text("engine_none").text("未检测到可用的 onnx 引擎（模型目录缺失）。").fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(style.th.text, 0.55f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        return;
    }

    widgets::groupLabel(ui, "grp_engine_paths", "模型路径", style);

    // 行：onnx 模型目录（文本输入）
    if (keywordMatch("onnx 模型 目录 det rec 路径 model", ctx.q)) {
        ctx.anyMatch = true;
        widgets::inputRow(ui, "row_onnx_model", "onnx 模型目录", "det / rec 模型所在目录",
            live.cfg.onnx_model_dir, "assets/models/PP-OCRv6", style, rowW, false);
    }

    // 行：onnxruntime.dll 路径（文本输入）
    if (keywordMatch("onnxruntime dll 路径 探测 runtime", ctx.q)) {
        ctx.anyMatch = true;
        widgets::inputRow(ui, "row_onnx_runtime", "onnxruntime.dll 路径", "留空则自动探测系统路径",
            live.cfg.onnx_runtime, "", style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_engine_det", "检测优化（onnx）", style);

    // 行：大图分块检测（开关）
    const bool tileOn = rs.cfg.det_tile_size > 0;
    if (keywordMatch("分块 检测 大图 tile 块", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_det_tile", "大图分块检测",
            "宽或高 ≥1200px 的图分块检测再合并，小字更准",
            tileOn,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.det_tile_size = v ? 384 : 0;   // 开 → 默认 384；关 → 0
                });
            },
            style, rowW, false);
    }

    // 子行：分块块大小（数值输入，渐进披露——仅分块开启时高亮）
    // 旧版是独立输入框；现按原型「dep 缩进 + 父开关关闭时降透明度」处理：
    // 分块关闭时该行说明前缀「（分块检测已关闭）」提示依赖关系。
    if (keywordMatch("分块 大小 px tile 块大小", ctx.q)) {
        ctx.anyMatch = true;
        const char* sub = tileOn ? "范围 64~4096，0 = 关闭分块" : "（分块检测已关闭）范围 64~4096";
        widgets::numRow<int>(ui, "row_det_tile_size", "分块块大小", sub,
            [](const AppState& s) { return s.cfg.det_tile_size; },
            [](AppState& s, int v) { s.cfg.det_tile_size = v; },
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return ocr_qf::clampTileSize(v); },
            "384", style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_engine_rec", "识别优化（onnx）", style);

    // 行：低置信度二次识别（开关）
    if (keywordMatch("二次识别 置信度 阈值 refine 重识别", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_rec_refine", "低置信度二次识别",
            "低于阈值的块放大后重识别，更可信才替换",
            rs.cfg.rec_refine,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.rec_refine = v;
                });
            },
            style, rowW, false);
    }

    // 子行：二次识别阈值（数值输入）
    if (keywordMatch("二次识别 阈值 置信度 threshold", ctx.q)) {
        ctx.anyMatch = true;
        widgets::numRow<double>(ui, "row_rec_threshold", "二次识别置信度阈值",
            rs.cfg.rec_refine ? "范围 0.1~0.99，默认 0.75" : "（二次识别已关闭）范围 0.1~0.99",
            [](const AppState& s) { return s.cfg.rec_refine_threshold; },
            [](AppState& s, double v) { s.cfg.rec_refine_threshold = v; },
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return ocr_qf::clampRefineThreshold(v); },
            "0.75", style, rowW, false);
    }

    // 行：低置信块增强预处理（开关）
    if (keywordMatch("增强 clahe 灰度 预处理 enhance 对比度", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_rec_enhance", "低置信块增强预处理",
            "灰度化 + CLAHE 对比度增强后再识别（需先开二次识别）",
            rs.cfg.rec_enhance,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.rec_enhance = v;
                });
            },
            style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_engine_ort", "推理性能（onnx，需重启引擎）", style);

    // 行：扩展图优化（开关）
    if (keywordMatch("图优化 扩展 ort graph 推理", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_ort_extended", "扩展图优化",
            "ORT 图分割等高级优化，推理更快；需重启引擎",
            rs.cfg.rec_graph_opt == 1,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.rec_graph_opt = v ? 1 : 0;
                });
            },
            style, rowW, false);
    }

    // 子行：推理线程数（数值输入，0=自动）
    if (keywordMatch("线程 线程数 并行 intra threads 推理", ctx.q)) {
        ctx.anyMatch = true;
        widgets::numRow<int>(ui, "row_intra_threads", "推理线程数", "0 = 自动（按核数）；显式值 1~256",
            [](const AppState& s) { return s.cfg.rec_intra_threads; },
            [](AppState& s, int v) { s.cfg.rec_intra_threads = v; },
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return ocr_qf::clampIntraThreads(v); },
            "0", style, rowW, false);
    }

    // 子行：内存 arena 上限（数值输入，MB）
    if (keywordMatch("内存 arena 上限 mb 显存 峰值", ctx.q)) {
        ctx.anyMatch = true;
        widgets::numRow<int>(ui, "row_arena_limit", "内存 arena 上限 MB", "0 = 关闭上界；范围 256~16384",
            [](const AppState& s) { return s.cfg.rec_arena_limit_mb; },
            [](AppState& s, int v) { s.cfg.rec_arena_limit_mb = v; },
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return ocr_qf::clampArenaLimitMb(v); },
            "2048", style, rowW, true);
    }
}

// ── AI 识别 ──
void renderAiPanel(eui::Ui& ui, const RenderState& rs, AppState& live,
                   const widgets::Style& style, float rowW, RowCtx& ctx) {
    widgets::groupLabel(ui, "grp_ai_service", "服务接入", style);

    // 行：AI API URL
    if (keywordMatch("ai api url 地址 接口 vision 接口", ctx.q)) {
        ctx.anyMatch = true;
        widgets::inputRow(ui, "row_ai_url", "AI API URL",
            "OpenAI 兼容 vision 接口，填写后 AI 引擎才出现",
            live.cfg.ai_api_url, "http://127.0.0.1:11434/v1/chat/completions", style, rowW, false);
    }

    // 行：AI API Key
    if (keywordMatch("api key 密钥 令牌 token", ctx.q)) {
        ctx.anyMatch = true;
        widgets::inputRow(ui, "row_ai_key", "AI API Key", "可选，本地服务（如 Ollama）通常留空",
            live.cfg.ai_api_key, "", style, rowW, false);
    }

    // 行：AI 模型名
    if (keywordMatch("模型 名称 model 视觉模型", ctx.q)) {
        ctx.anyMatch = true;
        widgets::inputRow(ui, "row_ai_model", "AI 模型名", "视觉模型，如 qwen2.5-vl、gpt-4o、glm-4v",
            live.cfg.ai_model, "", style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_ai_refine", "智能复核", style);

    // 行：低置信块 AI 复核（开关）
    const bool aiRefineOn = rs.cfg.ai_refine_enabled;
    if (keywordMatch("ai 复核 低置信 二次 视觉模型 重读", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_ai_refine", "低置信块 AI 复核",
            "裁小图交视觉模型重读；需先配置上方 URL，默认关闭",
            aiRefineOn,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.ai_refine_enabled = v;
                });
            },
            style, rowW, false);
    }

    // 复核未生效提醒（与旧版一致：开关开但 URL 未配置时警示）
    if (live.cfg.ai_refine_enabled && live.cfg.ai_api_url.empty()) {
        ui.text("ai_refine_warn").text("⚠ 已开启 AI 复核，但未配置上方 AI API URL，复核不会生效")
           .fontSize(widgets::scaledFont(style.fs, 12.0f)).fontWeight(700)
           .width(core::SizeValue::fill()).wrap(true)
           .color(style.warn)
           .horizontalAlign(core::HorizontalAlign::Left).build();
    }

    // 子行：复核触发阈值（数值）
    if (keywordMatch("复核 阈值 threshold 触发", ctx.q)) {
        ctx.anyMatch = true;
        widgets::numRow<double>(ui, "row_ai_refine_threshold", "复核触发阈值",
            aiRefineOn ? "范围 0.1~0.99，默认 0.9" : "（AI 复核已关闭）范围 0.1~0.99",
            [](const AppState& s) { return s.cfg.ai_refine_threshold; },
            [](AppState& s, double v) { s.cfg.ai_refine_threshold = v; },
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return ocr_qf::clampRefineThreshold(v); },
            "0.9", style, rowW, false);
    }

    // 子行：复核块数上限（数值）
    if (keywordMatch("复核 块数 上限 max 数量", ctx.q)) {
        ctx.anyMatch = true;
        widgets::numRow<int>(ui, "row_ai_refine_max", "复核块数上限",
            aiRefineOn ? "单次最多复核块数，范围 1~20，默认 5" : "（AI 复核已关闭）范围 1~20",
            [](const AppState& s) { return s.cfg.ai_refine_max_blocks; },
            [](AppState& s, int v) { s.cfg.ai_refine_max_blocks = v; },
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return ocr_qf::clampAiRefineMaxBlocks(v); },
            "5", style, rowW, true);
    }
}

// ── 识别后行为 ──
// 注：本面板所有行都只读 rs.cfg（快照）写回走 mutateConfigNow，
// 不直接读 live 的字符串字段，故 live 参数保留签名一致性但不使用。
void renderBehaviorPanel(eui::Ui& ui, const RenderState& rs, AppState& /*live*/,
                         const widgets::Style& style, float rowW, RowCtx& ctx) {
    widgets::groupLabel(ui, "grp_behavior_copy", "复制", style);

    // 行：识别后自动复制（开关）
    if (keywordMatch("自动复制 剪贴板 copy 复制", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_auto_copy", "识别后自动复制",
            "翻译有效则复制译文，否则复制原文",
            rs.cfg.auto_copy,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.auto_copy = v;
                });
            },
            style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_behavior_toast", "提示弹窗", style);

    // 行：复制成功提示弹窗（开关）
    const bool toastOn = rs.cfg.toast_enabled;
    if (keywordMatch("toast 提示 弹窗 复制成功 通知", ctx.q)) {
        ctx.anyMatch = true;
        widgets::switchRow(ui, "row_toast_enabled", "复制成功提示弹窗",
            "仅在自动复制开启且为截图/剪贴板图时生效",
            toastOn,
            [](bool v) {
                app::mutateConfigNow([v](AppState& st) {
                    st.cfg.toast_enabled = v;
                });
            },
            style, rowW, false);
    }

    // 子行：提示持续时长（滑块 + chip，秒）
    if (keywordMatch("提示 时长 秒 duration 时间", ctx.q)) {
        ctx.anyMatch = true;
        widgets::sliderRow(ui, "row_toast_dur", "提示持续时长", "0 = 不弹出",
            rs.cfg.toast_duration_sec, ocr_qf::kClampToastDurMin, ocr_qf::kClampToastDurMax, 0.5f, "秒",
            [](float val) {
                app::mutateConfigDefer([val](AppState& st) {
                    st.cfg.toast_duration_sec = ocr_qf::clampToastDuration(val);
                });
            },
            style, rowW, false);
    }

    // 子行：提示第一行字号（滑块 + chip）
    if (keywordMatch("提示 字号 文字 大小 第一行 已复制", ctx.q)) {
        ctx.anyMatch = true;
        widgets::sliderRow(ui, "row_toast_fs1", "提示第一行字号", "「已复制」行文字大小",
            rs.cfg.toast_font_size_line1, ocr_qf::kClampToastFsMin, ocr_qf::kClampToastFsMax, 1.0f, "px",
            [](float val) {
                app::mutateConfigDefer([val](AppState& st) {
                    st.cfg.toast_font_size_line1 = ocr_qf::clampToastFontSize(val);
                });
            },
            style, rowW, false);
    }

    // 子行：提示第二行字号（滑块 + chip）
    if (keywordMatch("提示 字号 文字 大小 第二行 识别文本", ctx.q)) {
        ctx.anyMatch = true;
        widgets::sliderRow(ui, "row_toast_fs", "提示第二行字号", "识别文本行文字大小",
            rs.cfg.toast_font_size, ocr_qf::kClampToastFsMin, ocr_qf::kClampToastFsMax, 1.0f, "px",
            [](float val) {
                app::mutateConfigDefer([val](AppState& st) {
                    st.cfg.toast_font_size = ocr_qf::clampToastFontSize(val);
                });
            },
            style, rowW, true);
    }
}

// ── 高级与数据 ──
void renderAdvancedPanel(eui::Ui& ui, const RenderState& rs, AppState& live,
                         const widgets::Style& style, float rowW, RowCtx& ctx) {
    widgets::groupLabel(ui, "grp_adv_data", "数据", style);

    // 行：配置文件位置（按钮：打开所在目录）
    if (keywordMatch("config ini 配置 文件 路径 目录", ctx.q)) {
        ctx.anyMatch = true;
        widgets::actionRow(ui, "row_config_dir", "配置文件位置", "exe 同目录 config.ini，所有修改即时落盘",
            "打开目录", kIconFolderOpen, false, true,
            []() {
                // 打开 exe 所在目录（资源管理器选中 config.ini）
                const std::string dir = exeDir();
                const std::string file = dir + "config.ini";
                // ShellExecuteA 打开目录并选中文件（/select 参数）
                ShellExecuteA(nullptr, "open", dir.c_str(),
                              ("/select \"" + file + "\"").c_str(), nullptr, SW_SHOWNORMAL);
            },
            style, rowW, false);
    }

    widgets::groupLabel(ui, "grp_adv_ops", "操作", style);

    // ⚠ 跨帧回调安全（2026-12-08/12-10 闪退修复同款根因）：
    // live 是 renderSettingsPage 的引用参数（绑定 g_appState），但引用参数
    // 本身存在于本函数栈帧；[&live] 捕获在 MSVC 下可能经栈帧间接访问，
    // 回调触发时（用户点击按钮）本函数早已返回 → 悬垂。
    // 修法：按值捕获 AppState* 指针。g_appState 是进程级全局单例，
    // 指针跨帧稳定（与项目既有模式一致，见 ui_state.hpp 的 g_appState 注释）。
    AppState* stPtr = &live;

    // 行：重启应用（按钮）
    if (keywordMatch("重启 restart 生效 重新启动", ctx.q)) {
        ctx.anyMatch = true;
        widgets::actionRow(ui, "row_restart", "重启应用", "让「下次启动生效」的开关立即应用",
            "重启", kIconRestart, false, !rs.busy,
            [stPtr]() { restartApp(*stPtr); },
            style, rowW, false);
    }

    // 行：退出应用（按钮）
    if (keywordMatch("退出 exit 关闭应用 结束", ctx.q)) {
        ctx.anyMatch = true;
        widgets::actionRow(ui, "row_exit", "退出应用", "保存配置后直接关闭应用",
            "退出", kIconExit, false, !rs.busy,
            [stPtr]() { exitApp(*stPtr); },
            style, rowW, false);
    }

    // 行：恢复默认设置（危险色按钮 + 二次确认）
    // 注：resetConfirmPending 存于 AppState（跨窗口实例存活）。用户点了
    // 第一次确认后关闭设置窗口，再打开时仍是「确认恢复？」态——这是有意的：
    // 让用户明确看到自己有一次未完成的恢复操作，避免误触即清空。
    if (keywordMatch("恢复 默认 重置 reset 清空", ctx.q)) {
        ctx.anyMatch = true;
        const bool confirmed = live.resetConfirmPending;
        widgets::actionRow(ui, "row_reset", "恢复默认设置",
            confirmed ? "再次点击「确认恢复」将清空全部自定义项" : "清空全部自定义项，需二次确认",
            confirmed ? "确认恢复？" : "恢复默认…", kIconReset, true, true,
            [stPtr]() {
                if (!stPtr->resetConfirmPending) {
                    // 第一次点击：进入待确认态（按钮变「确认恢复？」）
                    {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        stPtr->resetConfirmPending = true;
                    }
                    app::requestUpdate();
                    return;
                }
                // 第二次点击：执行恢复默认（cfg = defaultConfig，落盘 + 刷新）
                app::mutateConfigNow([](AppState& st) {
                    st.cfg = ocr_qf::defaultConfig();
                    st.resetConfirmPending = false;
                });
            },
            style, rowW, false);
    }

    // 行：关于（版本 chip，无按钮）
    if (keywordMatch("关于 版本 version 信息 about", ctx.q)) {
        ctx.anyMatch = true;
        widgets::settingRow(ui, "row_about", "关于", "OCR QF 屏幕文字识别工具",
            style, rowW, true,
            [&](eui::Ui& ui2, float) {
                // 版本 chip（只读信息，无交互）
                ui2.stack("row_about.chip").width(72.0f).height(24.0f)
                   .content([&] {
                    ui2.rect("row_about.chip.bg").width(core::SizeValue::fill()).height(core::SizeValue::fill())
                       .radius(6.0f)
                       .color(components::theme::withOpacity(style.th.text, 0.07f)).build();
                    ui2.text("row_about.chip.t").text(ocr_qf::kAppVersion)
                       .fontSize(widgets::scaledFont(style.fs, 11.0f))
                       .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                       .color(components::theme::withOpacity(style.th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Center)
                       .verticalAlign(core::VerticalAlign::Center).build();
                   })
                   .build();
            });
    }
}

} // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 主入口：侧栏 + 内容区
// ═══════════════════════════════════════════════════════════════════════════
void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style,
                        float totalW, float totalH, float contentW) {
    const auto& th = style.th;
    const float fs = style.fs;

    // ── 响应式断点（与原型一致）──
    // ≥720px：侧栏 190px 常驻；<720px：侧栏收窄为图标栏（56px）。
    // 更窄的断点（移动端单列）不在桌面设置窗口考虑范围（窗口最小 520px）。
    // 导航宽用 settingsNavWidth 统一推导（与 main.cpp 的 scrollView 宽度
    // 计算共用同一函数，杜绝两处脱节——旧版 UI 问题之一）。
    const bool narrow = totalW < kSettingsNarrowW;
    const float navW = settingsNavWidth(totalW);
    const float navPad = narrow ? 8.0f : 10.0f;
    // contentW 由调用方传入（右侧滚动区实际可用宽）。兜底 240 防极窄窗口下变负。
    const float safeContentW = std::max(240.0f, contentW);
    const float contentPad = narrow ? 12.0f : 22.0f;
    // 行宽：内容区宽 - 左右内边距。兜底 240 防极窄窗口下变负（旧版 UI 问题之一）。
    const float rowW = std::max(240.0f, safeContentW - 2.0f * contentPad);

    // ── 当前分类与搜索查询 ──
    int catIdx = rs.settingsCat;
    if (catIdx < 0 || catIdx >= static_cast<int>(SettingsCat::Count)) catIdx = 0;
    const std::string q = normalizeQuery(rs.settingsQuery);

    // tipZ 计数器（ⓘ 浮层用；新版行式列表未用 ⓘ，保留兼容）
    int tipZ = 2000;

    // 根容器：横向双栏（左导航 + 右内容）。
    // 导航栏自包含底色（stack 叠层：surface 矩形铺底 + 内容叠其上），
    // 与标题栏同款表面色、视觉连续；调用方无需另铺底色。
    ui.row("settings.page").width(core::SizeValue::fill()).height(core::SizeValue::fill())
       .gap(0.0f)
       .content([&] {
        // ══════ 左侧导航栏（自包含底色）══════
        ui.stack("settings.nav").width(navW).height(core::SizeValue::fill())
           .content([&] {
            // ① 底色层：surface 矩形铺满（zIndex 低，垫底）
            ui.rect("settings.nav.bg")
               .size(core::SizeValue::fill(), core::SizeValue::fill())
               .color(th.surface).build();
            // ② 内容层：品牌 / 搜索 / 导航项 / 底部状态（zIndex 高，叠上）
            ui.column("settings.nav.col")
               .size(core::SizeValue::fill(), core::SizeValue::fill())
               .padding(navPad).gap(10.0f)
               .zIndex(1)
               .content([&] {
                // 品牌行（窄屏隐藏文字）
                if (!narrow) {
                    ui.text("settings.nav.brand").text("OCR QF · 设置")
                       .fontSize(widgets::scaledFont(fs, 12.0f)).fontWeight(500)
                       .color(th.text).build();
                }

                // 搜索框（窄屏隐藏——图标栏放不下输入框）
                // 宽度 = 导航栏宽 - 左右内边距（input.size 只收 float，
                // 导航栏在 row 里宽度固定，故可直接算出）。
                if (!narrow) {
                    auto search = components::input(ui, "settings.search");
                    search.size(navW - 2.0f * navPad, 30.0f)
                          .fontSize(widgets::scaledFont(fs, 11.0f))
                          .value(live.settingsQuery)
                          .placeholder("搜索设置…")
                          .theme(th);
                    // 2026-12-11 UI 审查修复：搜索框默认底色 = surface，与导航栏
                    // 底色（同为 surface）完全相同 + 边框极淡，输入框在导航栏里
                    // 「隐形」。现改用 InputStyle 覆盖：底色压暗一档形成「凹陷输入
                    // 区」视觉暗示，边框提到可见亮度，placeholder 提亮到 ~4.5:1。
                    // style_ 按值拷贝进 Element，引用 th 静态对象安全。
                    {
                        components::InputStyle is(th);
                        is.background = core::mixColor(th.surface,
                                         components::theme::color(0.0f, 0.0f, 0.0f, 1.0f), 0.28f);
                        is.border = components::theme::withOpacity(th.border, 0.9f);
                        is.placeholder = components::theme::withOpacity(th.text, 0.55f);
                        search.style(is);
                    }
                    // ⚠ 跨帧回调安全：同 renderAdvancedPanel 的 stPtr 模式——
                    // live 是引用参数（栈帧变量），[&live] 在 MSVC 下可能经栈帧
                    // 间接访问；改为按值捕获 AppState* 指针（g_appState 进程级稳定）。
                    // settingsQuery 写回即过滤（输入驱动重绘）。
                    AppState* stPtr = &live;
                    search.onChange([stPtr](const std::string& v) {
                        {
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            stPtr->settingsQuery = v;
                        }
                        app::requestUpdate();
                    });
                    search.build();
                }

                // 导航项（5 分类）。2026-12-11 UI 审查修复：旧版 40px 高 + 2px
                // 间距低于桌面端 44px 触控目标且过密易误点；现统一走 hpp 常量
                // kNavItemH(44) / kNavItemGap(4)。
                ui.column("settings.nav.items").width(core::SizeValue::fill()).gap(widgets::kNavItemGap)
                   .content([&] {
                    for (int i = 0; i < static_cast<int>(SettingsCat::Count); ++i) {
                        const auto& meta = settingsCatMeta(i);
                        const bool selected = (i == catIdx);
                        widgets::navItem(ui, std::string("settings.nav.item.") + std::to_string(i),
                            meta.icon, meta.navText, selected,
                            [i]() {
                                {
                                    std::lock_guard<std::mutex> lock(g_stateMtx);
                                    g_appState.settingsCat = i;
                                }
                                app::requestUpdate();
                            },
                            style, navW - 2.0f * navPad, widgets::kNavItemH);
                    }
                })
                .build();

                // 底部状态行（窄屏隐藏）：绿点 + 「修改自动保存到 config.ini」
                if (!narrow) {
                    // 用 fill 占满剩余空间把状态行推到底部
                    ui.column("settings.nav.spacer").width(core::SizeValue::fill())
                       .content([]() {}).build();
                    ui.row("settings.nav.status").gap(6.0f).alignItems(core::Align::CENTER)
                       .content([&] {
                        ui.rect("settings.nav.status.dot").width(6.0f).height(6.0f).radius(3.0f)
                           .color(components::theme::color(0.30f, 0.69f, 0.31f, 1.0f)).build();  // 绿点
                        // 2026-12-11 UI 审查修复：旧版 0.55f 不透明度对导航底色
                        // 对比度仅 ~3.4:1，10px 小字下低于 WCAG AA；提到 0.72f
                        // （与未选中导航文字一致，对比度 ~4.6:1）。
                        ui.text("settings.nav.status.text").text("修改自动保存到 config.ini")
                           .fontSize(widgets::scaledFont(fs, 10.0f))
                           .color(components::theme::withOpacity(th.text, 0.72f)).build();
                    })
                    .build();
                }
            })
            .build();
        })
        .build();

        // ══════ 右侧内容区 ══════
        // scrollView.size 只收 float（不收 SizeValue），故用调用方传入的
        // contentW / totalH 定尺寸（调用方已按响应式断点算好）。
        auto scroll = components::scrollView(ui, "settings.content");
        scroll.size(safeContentW, totalH).gap(0.0f).theme(th)
            .content([&](eui::Ui& ui2, float /*cw*/, float) {
                const auto& meta = settingsCatMeta(catIdx);

                // 页头：标题 + 副标题 + 「自动保存」徽标
                ui2.row("settings.header").width(core::SizeValue::fill()).gap(12.0f)
                   .alignItems(core::Align::START)
                   .content([&] {
                    ui2.column("settings.header.left").width(core::SizeValue::fill()).gap(3.0f)
                       .content([&] {
                        ui2.text("settings.header.title").text(meta.pageTitle)
                           .fontSize(widgets::scaledFont(fs, 15.0f)).fontWeight(500)
                           .color(th.text).build();
                        ui2.text("settings.header.desc").text(meta.pageDesc)
                           .fontSize(widgets::scaledFont(fs, 11.0f))
                           .color(components::theme::withOpacity(th.text, 0.55f)).build();
                    })
                    .build();
                    // 「自动保存」徽标（绿色底 + 绿字）。
                    // 2026-12-11 UI 审查修复：旧版绿字 (0.30,0.69,0.31) 对深绿黑底
                    // 对比度仅 ~3.2:1，10px 小字下低于 WCAG AA（4.5:1）；且徽标贴
                    // 窗口右缘。现提亮文字至 (0.42,0.80,0.44)（对比度 ~4.8:1），
                    // 并加 margin.right 与标题栏关闭按钮保持同一右缘对齐线。
                    ui2.stack("settings.header.badge").width(64.0f).height(22.0f)
                       .margin(0.0f, 0.0f, 12.0f, 0.0f)
                       .content([&] {
                        ui2.rect("settings.header.badge.bg").width(core::SizeValue::fill()).height(core::SizeValue::fill())
                           .radius(6.0f)
                           .color(components::theme::withAlpha(components::theme::color(0.30f, 0.69f, 0.31f, 1.0f), 0.14f)).build();
                        ui2.text("settings.header.badge.t").text("自动保存")
                           .fontSize(widgets::scaledFont(fs, 10.0f))
                           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                           .color(components::theme::color(0.42f, 0.80f, 0.44f, 1.0f))
                           .horizontalAlign(core::HorizontalAlign::Center)
                           .verticalAlign(core::VerticalAlign::Center).build();
                    })
                    .build();
                })
                .build();

                // 内容列：分组行式列表（按当前分类分派）
                ui2.column("settings.body").width(core::SizeValue::fill()).gap(2.0f)
                   .content([&] {
                    RowCtx ctx{live, tipZ, q, false};
                    // 左右内边距用 padding 包一层（行宽已扣除）
                    ui2.column("settings.body.pad").width(core::SizeValue::fill())
                       .padding(0.0f, contentPad)
                       .content([&] {
                        switch (static_cast<SettingsCat>(catIdx)) {
                            case SettingsCat::Appearance:
                                renderAppearancePanel(ui2, rs, live, style, rowW, ctx); break;
                            case SettingsCat::Engine:
                                renderEnginePanel(ui2, rs, live, style, rowW, ctx); break;
                            case SettingsCat::Ai:
                                renderAiPanel(ui2, rs, live, style, rowW, ctx); break;
                            case SettingsCat::Behavior:
                                renderBehaviorPanel(ui2, rs, live, style, rowW, ctx); break;
                            case SettingsCat::Advanced:
                                renderAdvancedPanel(ui2, rs, live, style, rowW, ctx); break;
                        }
                    })
                    .build();

                    // 搜索无匹配空态
                    if (!q.empty() && !ctx.anyMatch) {
                        ui2.text("settings.empty").text("没有匹配的设置项")
                           .fontSize(widgets::scaledFont(fs, 12.0f))
                           .width(core::SizeValue::fill())
                           .color(components::theme::withOpacity(th.text, 0.55f))
                           .horizontalAlign(core::HorizontalAlign::Center).build();
                    }
                })
                .build();
            });
        scroll.build();
    })
    .build();
}

} // namespace app