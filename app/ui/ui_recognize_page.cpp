// ─────────────────────────────────────────────────────────────────────────────
// ui_recognize_page.cpp — 识别页渲染实现。声明见 ui_recognize_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==0 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_recognize_page.hpp"
#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "core/text_fix.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace app {

namespace {

// ─────────────────────────────────────────────────────────────────────────────
// 结果卡拆分（2026-12-08 重构）：原 220 行单 lambda 按职责拆为下方静态函数。
// 硬性约束（违反即行为变化）：
//   · 元素 ID 与构建顺序不变（retained-mode 按 ID 跨帧识别；hitTest 逆序遍历）；
//   · 清空仍在一次 g_stateMtx 加锁内完成全部字段归零；
//   · 复制仍是「锁内取文本 → 锁外 setClipboardText → 锁内写状态」。
// ─────────────────────────────────────────────────────────────────────────────

// 原文警示判定结果（纯逻辑，无 UI）：供警示横幅与原文分段渲染共用，
// 消除拆分前横幅与原文渲染各算一遍的重复。
struct OrigWarnInfo {
    bool needReview = false;    // 是否显示顶部「需审核」横幅
    bool hasSegs = false;       // 分段信息可用（segs 与 blocks 一一对应）
    bool anySuspicious = false; // 存在需标黄的段（块级低置信 或 l/1 嫌疑）
    bool anyAiReviewed = false; // 存在 AI 复核块（需单独提示，幻觉风险下用户要能看出）
};

// 单块是否可疑（与顶部横幅同源判定）：块级低置信度 或 l/1 混淆嫌疑。
inline bool blockIsSuspicious(const ocr_qf::OcrBlock& b) {
    return b.confidence < kBlockLowConfidenceThreshold ||
           ocr_qf::looksLikeOneForEll(b.text);
}

// 汇总警示判定：needReview（横幅开关）+ 分段可用性 + 是否存在可疑段。
OrigWarnInfo computeOrigWarn(const RenderState& rs) {
    OrigWarnInfo info;
    info.needReview = rs.hasConfidence && (rs.lowConfidence || rs.lOneSuspect);
    info.hasSegs = rs.hasConfidence && !rs.segs.empty() &&
                   rs.segs.size() == rs.blocks.size();
    if (info.hasSegs) {
        for (size_t i = 0; i < rs.segs.size(); ++i) {
            const int bi = rs.segs[i].blockIndex;
            if (bi >= 0 && bi < static_cast<int>(rs.blocks.size()) &&
                blockIsSuspicious(rs.blocks[bi])) { info.anySuspicious = true; break; }
        }
    }
    // AI 复核块检测：任一复核块所在段存在即标记（与块级低置信独立——
    // 复核块 confidence=0 本就触发 blockIsSuspicious，这里单独收集是
    // 为了横幅文案能区分「低置信标黄」与「AI 复核提示」两种语义）。
    for (const auto& b : rs.blocks)
        if (b.reviewedByAI) { info.anyAiReviewed = true; break; }
    return info;
}

// 横幅文案（纯逻辑）：按 l/1 嫌疑与低置信的组合选文案。
// 文案与实际标黄范围对齐：仅当存在具体可疑块时才提示「已标黄」。
std::string buildWarnText(const RenderState& rs, const OrigWarnInfo& info) {
    char buf[112];
    if (rs.lOneSuspect && !rs.lowConfidence) {
        std::snprintf(buf, sizeof(buf),
                      "⚠ 检测到疑似 l/1 混淆（如 1 误识为 l），问题处已标黄，建议人工核对");
    } else if (rs.lOneSuspect && rs.lowConfidence) {
        std::snprintf(buf, sizeof(buf),
                      "⚠ 可信度较低（%.0f%%）且疑似 l/1 混淆，问题处已标黄，建议人工核对",
                      rs.confidence * 100.0);
    } else if (info.anySuspicious) {
        std::snprintf(buf, sizeof(buf),
                      "⚠ 部分行可信度较低，问题行已标黄，建议人工核对");
    } else {
        std::snprintf(buf, sizeof(buf),
                      "⚠ 识别可信度较低（%.0f%%），结果可能有误，建议人工核对",
                      rs.confidence * 100.0);
    }
    return std::string(buf);
}

// AI 复核横幅文案（2026-12-10 新增）：复核块已由 AI 重读替换，但 AI 无
// 置信度且可能被幻觉改错，必须明确提示用户核对——这是「无条件替换」
// 策略的安全网。文案与复核块数联动，让用户知道改动规模。
std::string buildAiReviewText(int count) {
    char buf[112];
    std::snprintf(buf, sizeof(buf),
                  "✦ 已用 AI 复核 %d 个低置信块并替换结果，AI 可能出错，建议人工核对",
                  count);
    return std::string(buf);
}

// ── 自适应高度横幅（2026-12-10 字号溢出修复）──
// 原实现把横幅高度写死为 34.0f，但文字按 scaledFont 随 ui.font_size 缩放：
// fs=13 时字号 13px（行高 ≈ 13*1.2 ≈ 16px，34px 容器绰绰有余）；
// fs=40（设置页上限）时字号 40px（行高 ≈ 48px），固定 34px 的容器装不下，
// 文字从底色块上下溢出到卡片外——这就是用户报告的「提醒突出到框外面」。
// 修复思路：高度改为「行数 × 行高 + 上下内边距」推算，并给足左右内缩，
// 使换行发生在色块内部而不是超出色块宽度。
// 行高系数 1.2 与 SDK runtime_render.h 的 effectiveLineHeight 默认值一致
// （fontSize * 1.2f），改这里必须同步改那里，否则推算再次失准。
constexpr float kBannerLineHeightRatio = 1.2f;
constexpr float kBannerPadV = 8.0f;    // 上下内边距（色块与文字之间的呼吸）
constexpr float kBannerPadH = 12.0f;   // 左右内缩（换行发生在此宽度内）

// 按可用宽度推算文案行数，据此算横幅高度。
// CJK 汉字宽度 ≈ 字号（em 方块）；ASCII 宽度取 0.55em。用估算而非精确
// 测量：这里只需要「行数别少估」，估算偏大只会让色块略高，不会溢出。
// 若真实行数多于估算（极端窄栏），文字仍会溢出，故行数下限取 1、
// 并让容器高度至少容纳一行文字的实际行高。
float bannerHeightFor(const std::string& text, float fontSize, float boxW) {
    // 可用排版宽度：扣掉左右内缩。窄到非正数时按一行算（避免除零/负高）。
    float availW = boxW - 2.0f * kBannerPadH;
    if (availW < fontSize) availW = fontSize;   // 至少容得下一个字，防退化
    // 按字符类型累计显示宽度，得到估算总行数。
    float widthUsed = 0.0f;
    int lines = 1;
    for (unsigned char ch : text) {
        // UTF-8 多字节：首字节 >= 0x80 的字节序列按一个 CJK 字符计宽，
        // 后续连续字节（10xxxxxx）跳过，避免一个汉字被算成 3 个字宽。
        if ((ch & 0xC0) == 0x80) continue;
        const float cw = (ch < 0x80) ? fontSize * 0.55f : fontSize;
        if (widthUsed + cw > availW && widthUsed > 0.0f) { ++lines; widthUsed = cw; }
        else { widthUsed += cw; }
    }
    const float lineH = fontSize * kBannerLineHeightRatio;
    // 高度至少一行文字 + 上下内边距；行数多时线性增长。
    return lines * lineH + 2.0f * kBannerPadV;
}

// ── AI 服务商预设表（2026-12-10 方案 A）──
// 识别页「AI 快捷配置」的六家服务商：选一家 → 自动回填 AI API URL +
// 模型名，免手抄（Ollama 本地地址 / 云端兼容端点）。与设置页 AI 卡共用
// 同一组 cfg 字段（ai_api_url / ai_api_key / ai_model），两处互通。
// 六家均提供 OpenAI 兼容 vision 接口（ai_engine.cpp 构造的就是标准
// chat completions 请求体），差异只在端点与推荐模型名——与设置页
// 「AI 服务商」枚举已删除的结论一致（2026-12-10）：运行时行为无差异。
struct AiProviderPreset {
    const char* name;   // 分段按钮文案
    const char* url;    // 回填的 AI API URL
    const char* model;  // 回填的推荐模型名（用户可再改）
};
constexpr AiProviderPreset kAiProviders[] = {
    // Ollama 本地默认端点 + 常用视觉模型（本地服务 Key 留空即可）
    {"Ollama",  "http://127.0.0.1:11434/v1/chat/completions", "qwen2.5-vl"},
    // OpenAI 官方
    {"OpenAI",  "https://api.openai.com/v1/chat/completions", "gpt-4o"},
    // DeepSeek
    {"DeepSeek","https://api.deepseek.com/v1/chat/completions", "deepseek-vl"},
    // Kimi（Moonshot）
    {"Kimi",    "https://api.moonshot.cn/v1/chat/completions", "moonshot-v1-8k-vision-preview"},
    // Zhipu（智谱）
    {"Zhipu",   "https://open.bigmodel.cn/api/paas/v4/chat/completions", "glm-4v-flash"},
    // 自定义：URL/模型名留空，由用户自填（端点随服务商变化，不预填）
    {"自定义",  "", ""},
};
constexpr int kAiProviderCount = static_cast<int>(sizeof(kAiProviders) / sizeof(kAiProviders[0]));

// ── 按钮区块高度推算（2026-12-10 方案 A）──
// EUI-NEO 布局引擎只有 START/CENTER/END 三档对齐、无 STRETCH，双栏无法
// 声明式等高；因此采用「先量右栏内容高度、再把左栏底板显式设为
// max(内容高, 右栏高)」的推算方案。actionsBlockHeight 就是按钮行的
// 高度料，必须与 renderResultActions 的实际渲染保持同步。
float actionsBlockHeight() {
    return 38.0f + 8.0f;   // 按钮 38 + 区块间隙 8
}

// 区块 1：需审核警示横幅（置顶黄色提示）。底色 rect 垫底 + 文字叠放居中。
// aiReviewedCount > 0 时额外渲染一条「AI 复核」横幅（蓝色系，与黄色
// 警示区分：复核是「已处理但需核对」，警示是「结果可疑」）。
// 文字用 wrap(true) + maxWidth：wrap 只按可用宽度换行，不显式限宽时长文本
// 会横向冲出色块（用户报告的「突出到框外面」的另一半原因）。
void renderWarnBanner(eui::Ui& ui, float inW, const RenderState& rs,
                      const OrigWarnInfo& info, const core::Color& thWarn,
                      const widgets::Style& style) {
    const std::string warnBuf = buildWarnText(rs, info);
    const float fsWarn = widgets::scaledFont(style.fs, 13.0f);
    const float hWarn = bannerHeightFor(warnBuf, fsWarn, inW);
    ui.stack("warn_conf_row").width(inW).height(hWarn)
       .content([&] {
        ui.rect("warn_conf_bg")
           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
           .color(components::theme::withAlpha(thWarn, 0.16f))
           .radius(8.0f).build();
        ui.text("warn_conf_txt")
           .text(warnBuf).fontSize(fsWarn).fontWeight(700)
           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
           .wrap(true).maxWidth(std::max(0.0f, inW - 2.0f * kBannerPadH))
           .color(thWarn)
           .horizontalAlign(core::HorizontalAlign::Center)
           .verticalAlign(core::VerticalAlign::Center).build();
    }).build();
    // AI 复核横幅：仅当本次有复核块时渲染。用主题主色（primary）而非
    // 警示黄——复核块已被替换，语义是「已处理、请核对」，不是「可疑」。
    if (rs.aiReviewedCount > 0) {
        const std::string aiBuf = buildAiReviewText(rs.aiReviewedCount);
        const core::Color thPrimary = style.th.primary;
        const float hAi = bannerHeightFor(aiBuf, fsWarn, inW);
        ui.stack("warn_ai_row").width(inW).height(hAi)
           .content([&] {
            ui.rect("warn_ai_bg")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .color(components::theme::withAlpha(thPrimary, 0.14f))
               .radius(8.0f).build();
            ui.text("warn_ai_txt")
               .text(aiBuf).fontSize(fsWarn).fontWeight(700)
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .wrap(true).maxWidth(std::max(0.0f, inW - 2.0f * kBannerPadH))
               .color(thPrimary)
               .horizontalAlign(core::HorizontalAlign::Center)
               .verticalAlign(core::VerticalAlign::Center).build();
        }).build();
    }
}

// ── 编辑提示文案高度（与横幅同一套溢出防治思路）──
// 「编辑模式：直接修改下方文本……」原来是裸 text + wrap(true) 无显式限宽，
// 字号变大时长文本会横向冲出卡片内容区（与横幅溢出同源：wrap 按可用宽度
// 换行，但可用宽度未被显式约束时推算会偏大）。这里按行估算高度并限宽，
// 保证提示完整落在卡片内。
void renderEditHint(eui::Ui& ui, float inW, const widgets::Style& style) {
    constexpr const char* kHint = "编辑模式：直接修改下方文本，复制时将使用修正版。";
    const float fsHint = widgets::scaledFont(style.fs, 11.0f);
    const float textW = std::max(0.0f, inW);
    const float h = bannerHeightFor(kHint, fsHint, textW);
    ui.text("txt_edit_hint")
       .text(kHint).fontSize(fsHint)
       .width(textW).height(h)
       .wrap(true).maxWidth(textW)
       .color(components::theme::withOpacity(style.th.text, 0.72f)).build();
}

// 区块 2：复制/清空/编辑按钮行。放在卡片最上方，避免结果很长时按钮被推到底部。
// 复制按钮用强调色（primary），清空/编辑为中性色，形成视觉区分。
// ── 轻量编辑（2026-12-10 方案 C 吸收）──
// 「编辑」按钮切换 editMode：进入后原文区变可编辑输入框（editedText 缓冲），
// 「复制OCR内容」按钮在有修正时变为「复制修正版」并复制 editedText。
// ── 按钮自适应宽度（2026-12-10 方案 A）──
// 原实现四按钮等宽（quadW），窄栏（双栏右栏 ~280px）时按钮文字被截断
// （用户截图「复...」）。改为按文案长度估算每个按钮的固有宽：
//   · 估算总宽 <= inW → 按各自估算宽渲染（窄栏时四按钮文案完整）；
//   · 估算总宽 >  inW → 退化为等宽 quadW（宽屏时视觉整齐，文字按
//     maxLines(1)+Ellipsis 收敛，不越框）。
// 估算口径与 bannerHeightFor 一致：CJK 按 1em、ASCII 按 0.55em 累计。
void renderResultActions(eui::Ui& ui, float inW, AppState& live,
                         const widgets::Style& style) {
    const auto& th = style.th;
    const float btnGap = 8.0f;
    const float btnH = 38.0f;
    const float fsBtn = widgets::scaledFont(style.fs, 13.0f);
    // 四按钮文案（与下方 .text() 一致；改文案需同步此处，估算才准）。
    const bool hasEdits = live.hasEdits;
    const char* labelOcr = hasEdits ? "复制修正版" : "复制OCR内容";
    const char* labelTrans = "复制翻译";
    const char* labelEdit = live.editMode ? "退出编辑" : "编辑";
    const char* labelClear = "清空";
    // 按 UTF-8 码点估算文案宽度：CJK 按 1em、ASCII 按 0.55em 累计
    // （与 bannerHeightFor 的宽度估算同一套规则，保持口径一致）。
    auto textWidth = [](const char* s, float fs) {
        float w = 0.0f;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ) {
            if ((*p & 0xC0) != 0x80) w += (*p < 0x80) ? 0.55f : 1.0f;
            ++p;
        }
        return w * fs;
    };
    // 图标占位：按钮内图标字形宽约 iconFont*1.15，与文案间还有小间隙。
    const float iconW = fsBtn * 0.92f * 1.15f;
    const float innerPad = 16.0f;   // 按钮左右内边距（经验值）
    const float wOcr = iconW + textWidth(labelOcr, fsBtn) + innerPad;
    const float wTrans = iconW + textWidth(labelTrans, fsBtn) + innerPad;
    const float wEdit = iconW + textWidth(labelEdit, fsBtn) + innerPad;
    const float wClear = iconW + textWidth(labelClear, fsBtn) + innerPad;
    const float estTotal = wOcr + wTrans + wEdit + wClear + 3.0f * btnGap;
    // 等宽回退值（四列均分）：估算总宽超过可用宽时用等宽（文字按
    // maxLines(1)+Ellipsis 收敛），否则按各自估算宽渲染（文案完整）。
    const float quadW = (inW - 3.0f * btnGap) / 4.0f;
    const bool useEstimate = (estTotal <= inW);
    const float wBtnOcr = useEstimate ? wOcr : quadW;
    const float wBtnTrans = useEstimate ? wTrans : quadW;
    const float wBtnEdit = useEstimate ? wEdit : quadW;
    const float wBtnClear = useEstimate ? wClear : quadW;

    ui.row("btn_copy_row").width(inW).gap(btnGap)
       .content([&] {
        auto btnCopyOcr = components::button(ui, "btn_copy_ocr");
        // 有修正时按钮文案变「复制修正版」，复制 editedText（用户改过的版本）。
        btnCopyOcr.icon(0xF0C5).text(labelOcr)
               .size(wBtnOcr, btnH).fontSize(fsBtn).theme(th, true);
        btnCopyOcr.onClick([&live]() {
            std::string text;
            {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                text = live.hasEdits ? live.editedText : live.originalText;
            }
            if (!text.empty()) {
                setClipboardText(text);
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.status = live.hasEdits ? "修正版已复制到剪贴板" : "OCR 内容已复制到剪贴板";
                app::requestUpdate();
            }
        });
        btnCopyOcr.build();

        auto btnCopyTrans = components::button(ui, "btn_copy_trans");
        btnCopyTrans.icon(0xF0C5).text(labelTrans)
               .size(wBtnTrans, btnH).fontSize(fsBtn).theme(th, true);
        btnCopyTrans.onClick([&live]() {
            std::string text;
            {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                text = live.translatedText;
            }
            if (!text.empty()) {
                setClipboardText(text);
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.status = "译文已复制到剪贴板";
                app::requestUpdate();
            }
        });
        btnCopyTrans.build();

        // 编辑：切换 editMode。进入编辑时初始化 editedText = originalText
        //（若已有修正则保留修正内容，不重置）；退出时若 hasEdits 提示。
        auto btnEdit = components::button(ui, "btn_edit");
        btnEdit.icon(0xF044).text(labelEdit)
               .size(wBtnEdit, btnH).fontSize(fsBtn).theme(th, false);
        btnEdit.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.editMode = !live.editMode;
            if (live.editMode && live.editedText.empty())
                live.editedText = live.originalText;   // 首次进入：以原文为编辑起点
            live.status = live.editMode ? "已进入编辑模式" : "已退出编辑模式";
            app::requestUpdate();
        });
        btnEdit.build();

        // 清空：清除当前显示的所有识别结果内容（原文/译文/块/分段/
        // 可信度/警示标志/性能磁贴），并重置折叠状态。性能磁贴归零后
        // 显示 "—"（fmtMs/fmtConfidence 对 0 值的行为见其实现）。
        auto btnClear = components::button(ui, "btn_clear");
        btnClear.icon(0xF1F8).text(labelClear)
               .size(wBtnClear, btnH).fontSize(fsBtn).theme(th, false);
        btnClear.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.originalText.clear();
            live.translatedText.clear();
            live.blocks.clear();
            live.segs.clear();
            live.confidence = 0.0;
            live.hasConfidence = false;
            live.lowConfidence = false;
            live.lOneSuspect = false;
            live.aiReviewedCount = 0;
            live.aiRefineMs = 0.0;
            live.aiCandidateCount = 0;
            live.refineMs = 0.0;
            live.memPeakMb = 0.0;
            live.aiCropMs = 0.0;
            live.aiHttpMs = 0.0;
            live.aiParseMs = 0.0;
            live.aiReqCount = 0;
            live.aiCropsBytes = 0.0;
            live.aiChangedCount = 0;
            live.translationOk = false;
            live.engineStartMs = 0.0;
            live.ocrMs = 0.0;
            live.engineStopMs = 0.0;
            live.translateMs = 0.0;
            live.totalMs = 0.0;
            live.collapseOrig = false;
            live.collapseTrans = false;
            // 图文对照与编辑状态复位（2026-12-10 方案 B/C）：
            // shotPath 保留——清空只抹结果，原图预览仍可用（用户可能想
            // 对照图片再重新识别）；selectedBlockIdx/editMode/editedText/
            // hasEdits 归零。collapsePreview 不重置（阅读偏好）。
            live.shotW = 0;
            live.shotH = 0;
            live.selectedBlockIdx = -1;
            live.editMode = false;
            live.editedText.clear();
            live.hasEdits = false;
            // collapseMetrics 不重置：折叠状态是用户的阅读偏好，与结果
            // 内容无关（区别于 collapseOrig/Trans 的「结果清空即复位」）。
            live.status = "已清空识别结果";
            app::requestUpdate();
        });
        btnClear.build();
    }).build();
}

// 原文内容区（三分支）：空占位 / 分段着色（问题块段警示黄）/ 整体正常色。
// ── 图文联动 + 轻量编辑（2026-12-10 方案 B/C）──
// · 每个分段加 onClick：点击段 → selectedBlockIdx 联动高亮对应 bbox；
// · editMode=true 时整个原文区切换为可编辑 multiline 输入框（编辑缓冲
//   editedText），退出编辑后恢复只读分段视图。
void renderOriginalContent(eui::Ui& ui, float inW, const RenderState& rs,
                           AppState& live, const OrigWarnInfo& info,
                           const core::Color& thWarn, const widgets::Style& style) {
    const float fs13 = widgets::scaledFont(style.fs, 13.0f);
    // ── 编辑模式：可编辑 multiline 输入框 ──
    // 输入框绑 editedText（独立缓冲，避免每帧被 originalText 回写覆盖——
    // 见 eui-neo-gui-app 技能「input 内部缓冲独立于应用 state」的坑）。
    if (rs.editMode) {
        renderEditHint(ui, inW, style);
        auto in = components::input(ui, "input_edit_orig");
        in.value(rs.editedText)
           .multiline(true).scrollbar(true)
           .size(inW, 160.0f)
           .fontSize(fs13).theme(style.th);
        in.onChange([&live](const std::string& v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.editedText = v;
            live.hasEdits = (v != live.originalText);
            app::requestUpdate();
        });
        in.build();
        return;
    }
    if (rs.originalText.empty()) {
        ui.text("txt_orig").text("(无)")
           .fontSize(fs13).width(core::SizeValue::fill())
           .maxLines(0).wrap(true).color(style.th.text).build();
    } else if (info.hasSegs && info.anySuspicious) {
        // 按块分段渲染：问题块段警示黄，正常块段正常色。
        // 段内换行（\n）保留在段文本里，视觉上与整体渲染一致。
        ui.column("orig_segs").width(core::SizeValue::fill()).gap(0.0f)
           .content([&] {
            for (size_t i = 0; i < rs.segs.size(); ++i) {
                const int bi = rs.segs[i].blockIndex;
                const bool suspect = bi >= 0 &&
                    bi < static_cast<int>(rs.blocks.size()) &&
                    blockIsSuspicious(rs.blocks[bi]);
                // 图文联动：点段 → 高亮对应块（再次点击取消）。
                ui.text("orig_seg_" + std::to_string(i))
                   .text(rs.segs[i].text)
                   .fontSize(fs13)
                   .width(core::SizeValue::fill())
                   .maxLines(0).wrap(true)
                   .color(suspect ? thWarn : style.th.text)
                   .onClick([&, bi]() {
                       if (bi < 0) return;
                       std::lock_guard<std::mutex> lock(g_stateMtx);
                       live.selectedBlockIdx = (live.selectedBlockIdx == bi) ? -1 : bi;
                       app::requestUpdate();
                   })
                   .build();
            }
        }).build();
    } else {
        // 无可疑块（或无分段信息）：整体正常色，不做任何变色。
        ui.text("txt_orig")
           .text(rs.originalText)
           .fontSize(fs13).width(core::SizeValue::fill())
           .maxLines(0).wrap(true).color(style.th.text).build();
    }
}

// ── 图文对照预览（2026-12-10 方案 B）──
// 预览缩放常量：适应宽度=1.0；手动缩放范围 0.5~4.0（滚轮/按钮共用）。
// 这些是显示层的临时会话值（不持久化），后续需要再加 config 键。
constexpr float kPreviewMinScale = 0.5f;
constexpr float kPreviewMaxScale = 4.0f;

// 计算 bbox 在预览容器内的绘制矩形（Contain 换算）。
// 图在容器内保持纵横比居中（fit=Contain 的渲染行为），显示宽 = min(容器宽,
// 容器高 * 原图宽高比) * previewScale（>1 时超出容器部分由 overflow Clip 裁剪）。
// 返回 {x, y, w, h}（容器局部坐标）；无图时由调用方保证不调用。
struct PreviewRect { float x, y, w, h; };
PreviewRect computePreviewRect(int shotW, int shotH, float contW, float contH, float scale) {
    // 容器内可用区域（Contain 的基准）：容器尺寸即基准框。
    const float aspect = static_cast<float>(shotW) / static_cast<float>(shotH);
    float dispW, dispH;
    if (contH * aspect <= contW) { dispW = contH * aspect; dispH = contH; }
    else                         { dispW = contW; dispH = contW / aspect; }
    // 手动缩放：以容器中心为锚点缩放（简单且不易漂移；光标锚点缩放后续再加）。
    dispW *= scale;
    dispH *= scale;
    return { (contW - dispW) * 0.5f, (contH - dispH) * 0.5f, dispW, dispH };
}

// 预览区主体：图片 + bbox 叠加框 + 缩放按钮行。在结果卡左栏调用。
// imgW/imgH：图片显示框宽（= 左栏宽）；imgH：图片显示框高（布局决定）。
// 注意：图片用固定高度容器（由调用方给），内部 fit=Contain 保持纵横比。
void renderPreview(eui::Ui& ui, float imgW, float imgH, const RenderState& rs,
                   AppState& live, const core::Color& thWarn,
                   const widgets::Style& style) {
    const auto& th = style.th;
    if (rs.shotPath.empty() || rs.shotW <= 0 || rs.shotH <= 0) return;

    // ── 容器高随内容收缩（2026-12-10 方案 A）──
    // 图片在容器内 fit=Contain 居中，实际显示高 = min(contH, contW/aspect)。
    // 图很扁（如 158x217 在宽容器里）时显示高可能远小于容器高，下方留出
    // 大片空白（用户截图里的左栏空档）。这里把容器高收敛到实际显示高：
    //   · 显示高 < 容器高 → 容器收到显示高（图片贴满，空白消失）；
    //   · 显示高 >= 容器高（图很瘦长或手动放大）→ 容器高不变（图仍被裁）。
    // 底板高度推算（下方 paneH）与本处共用同一公式，改这里必须同步。
    {
        const float aspect = static_cast<float>(rs.shotW) / static_cast<float>(rs.shotH);
        const float fitH = std::min(imgH, imgW / aspect);
        imgH = fitH;
    }
    // bbox 换算必须在容器高收缩之后做：computePreviewRect 以最终容器高为
    // 基准框，先收缩再换算，否则 bbox 按收缩前的容器高定位会整体错位。
    const PreviewRect pr = computePreviewRect(rs.shotW, rs.shotH, imgW, imgH, rs.previewScale);

    // ── 图片容器：固定高度，overflow 裁剪超出手动缩放 ──
    // clip(true)：手动放大（previewScale>1）时图片会超出容器，必须按布局框
    // 裁剪自身与子树，否则放大后的图会盖到栏头与缩放按钮行上。
    // 同时 bbox 叠加框也在这个 stack 内，一并被裁到图片区域内。
    //
    // ── 图片与选框同步缩放（2026-12-10 用户反馈修复）──
    // 旧实现：图片用 fill(容器) + fit=Contain，SDK 在「整个容器」内按原图
    // 宽高比自动居中缩放；而缩放只作用于 computePreviewRect 算出的 bbox
    // 显示矩形 → 图片尺寸/位置与 previewScale 完全脱节，表现为「只有选框
    // 变化、图片不动」。
    // 修法：图片显式定位到 bbox 显示矩形（pr = 容器内按原图比例 Contain
    // 后再乘 previewScale 的矩形），fit=Stretch 把图片拉伸到该矩形。
    // 显示矩形与原图同宽高比（Contain 保持比例），Stretch 拉伸不变形；
    // bbox 叠加框本来就用同一 pr 换算 → 图片与选框天然同步缩放。
    ui.stack("preview_img").width(imgW).height(imgH).clip(true)
       .content([&] {
        ui.image("preview_img_src")
           .source(rs.shotPath)
           .position(pr.x, pr.y).size(pr.w, pr.h)
           .fit(eui::ImageFit::Stretch).build();
        // ── bbox 叠加框（在图片之上）──
        // 每个块一个 rect：问题块黄框（warn 色）、AI 复核块蓝框（primary）、
        // 选中块加粗描边。框位置按 computePreviewRect 的换算映射到容器坐标。
        for (size_t i = 0; i < rs.blocks.size(); ++i) {
            const auto& b = rs.blocks[i];
            const float sx = pr.w / static_cast<float>(rs.shotW);
            const float sy = pr.h / static_cast<float>(rs.shotH);
            const float bx = pr.x + static_cast<float>(b.x) * sx;
            const float by = pr.y + static_cast<float>(b.y) * sy;
            const float bw = static_cast<float>(b.w) * sx;
            const float bh = static_cast<float>(b.h) * sy;
            const bool suspect = blockIsSuspicious(b);
            const bool selected = (static_cast<int>(i) == rs.selectedBlockIdx);
            // 选中框：primary 加粗；可疑框：warn；复核块：primary 细框。
            core::Color boxColor = selected ? th.primary
                               : (suspect ? thWarn : th.primary);
            float boxW = selected ? 2.5f : (suspect ? 1.8f : 1.2f);
            // 正常块默认不画框（太多框会糊成一片），只画可疑/复核/选中。
            if (!suspect && !b.reviewedByAI && !selected) continue;
            ui.rect("bbox_" + std::to_string(i))
               .position(bx, by).size(bw, bh)
               // ⚠ 必须显式给透明填充：rect 图元的 color 默认是不透明白
               // {1,1,1,1}，只设 border 不设 color 会让框内被白色实心块盖住
               // 图像（用户报告的「黄框内容为白色不透明」的根因）。
               .color(components::theme::color(0.0f, 0.0f, 0.0f, 0.0f))
               .border(boxW, boxColor)
               .radius(2.0f)
               .onClick([&, i]() {
                   std::lock_guard<std::mutex> lock(g_stateMtx);
                   live.selectedBlockIdx = (live.selectedBlockIdx == static_cast<int>(i)) ? -1 : static_cast<int>(i);
                   app::requestUpdate();
               })
               .build();
        }
    }).build();

    // ── 缩放按钮行：缩小 / 放大 / 适应 / 复位 + 尺寸提示 ──
    // 2026-12-10 用户反馈修复：小图（如 655x257）时尺寸提示文字超出左栏
    // 底板、跑到右栏区域。根因：四个按钮 + 间距 + 提示文字的总固有宽超过
    // imgW，Row 子项默认不收缩（flexShrink=0），溢出部分直接画到父框外。
    // 修法（与 renderResultActions 的按钮自适应宽度同一思路）：
    //   · 按文案估算提示文字宽，总宽放得下 → 按钮保持原宽、提示完整显示；
    //   · 放不下 → 压缩按钮宽（下限 kZoomBtnMinW，保证图标/两字文案可见），
    //     提示文字 maxWidth+Ellipsis 收敛，整行不再越框。
    const float btnW = 40.0f;          // − / + 按钮宽
    const float btnWFit = 52.0f;       // 适应 / 复位 按钮宽
    constexpr float kZoomBtnMinW = 32.0f;  // 按钮压缩下限（再小图标/文案不可读）
    const float fsZoom = widgets::scaledFont(style.fs, 11.0f);
    // 提示文字固有宽估算（与 renderResultActions::textWidth 同一口径：
    // CJK 1em、ASCII 0.55em；尺寸串全为 ASCII，直接按字符数算）。
    // 放大态多一段「 · 125%」（约 7 字符），按最长串估。
    const size_t sizeLen = std::snprintf(nullptr, 0, "%dx%d · 1000%%", rs.shotW, rs.shotH);
    const float sizeTextW = static_cast<float>(sizeLen) * 0.55f * fsZoom + 4.0f;
    const float zoomGap = 6.0f;
    // 按钮总宽：4 个按钮 + 4 个间隙。放不下时先压缩按钮（等比缩到下限），
    // 仍放不下才让提示文字 maxWidth+Ellipsis 收敛——保证整行永不越框。
    const float btnTotalFull = 2.0f * btnW + 2.0f * btnWFit;
    const float gapTotal = 4.0f * zoomGap;
    float btnScale = 1.0f;
    if (btnTotalFull + gapTotal + sizeTextW > imgW) {
        const float avail = std::max(kZoomBtnMinW * 4.0f,
                                     imgW - gapTotal - sizeTextW);
        btnScale = std::min(1.0f, avail / btnTotalFull);
    }
    const float btnW2 = btnW * btnScale;
    const float btnWFit2 = btnWFit * btnScale;
    const float sizeMaxW = std::max(0.0f, imgW - (2.0f * btnW2 + 2.0f * btnWFit2) - gapTotal);
    ui.row("preview_zoom_row").width(imgW).gap(zoomGap).alignItems(core::Align::CENTER)
       .content([&] {
        // 缩小：scale 减小（下限 kPreviewMinScale）
        auto btnMinus = components::button(ui, "btn_zoom_out");
        btnMinus.text("−").size(btnW2, 28.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
        btnMinus.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = std::max(kPreviewMinScale, live.previewScale * 0.8f);
            live.previewMode = 1;
            app::requestUpdate();
        });
        btnMinus.build();
        // 放大：scale 增大（上限 kPreviewMaxScale）
        auto btnPlus = components::button(ui, "btn_zoom_in");
        btnPlus.text("+").size(btnW2, 28.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
        btnPlus.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = std::min(kPreviewMaxScale, live.previewScale * 1.25f);
            live.previewMode = 1;
            app::requestUpdate();
        });
        btnPlus.build();
        // 适应：回 1.0（适应容器）
        auto btnFit = components::button(ui, "btn_zoom_fit");
        btnFit.text("适应").size(btnWFit2, 28.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th, false);
        btnFit.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = 1.0f;
            live.previewMode = 0;
            app::requestUpdate();
        });
        btnFit.build();
        // 复位：scale=1 且取消选中
        auto btnReset = components::button(ui, "btn_zoom_reset");
        btnReset.text("复位").size(btnWFit2, 28.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th, false);
        btnReset.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = 1.0f;
            live.previewMode = 0;
            live.selectedBlockIdx = -1;
            app::requestUpdate();
        });
        btnReset.build();
        // 尺寸与缩放提示
        char buf[48];
        if (rs.previewScale > 1.0f)
            std::snprintf(buf, sizeof(buf), "%dx%d · %.0f%%", rs.shotW, rs.shotH, rs.previewScale * 100.0f);
        else
            std::snprintf(buf, sizeof(buf), "%dx%d", rs.shotW, rs.shotH);
        ui.text("preview_size").text(buf)
           .fontSize(fsZoom)
           .color(components::theme::withOpacity(th.text, 0.72f))
           // maxWidth+Ellipsis：按钮压缩后仍放不下时，提示文字收敛到剩余
           // 空间内（不越框）；空间足够时 maxWidth 不生效，文字完整显示。
           .maxWidth(sizeMaxW)
           .overflow(core::overflow::Ellipsis)
           .horizontalAlign(core::HorizontalAlign::Left).build();
    }).build();
}

// 区块 3：通用「标签行 + 折叠按钮 + 内容区」。原文与译文结构同构，参数化复用。
// F：AppState 的折叠字段成员指针（collapseOrig / collapseTrans）；
// collapsed：当前折叠态（来自 RenderState 快照）；
// renderContent：内容区渲染回调（原文三分支 / 译文单文本）。
template <bool AppState::*F>
void renderCollapsibleBlock(eui::Ui& ui, float inW, AppState& live,
                            const std::string& labelId, const char* labelText,
                            const std::string& foldBtnId, bool collapsed,
                            const std::function<void()>& renderContent,
                            const widgets::Style& style) {
    auto& th = style.th;
    // 标签行：左「── 原文 ──」+ 右折叠按钮（row 内水平排列）。
    ui.row(labelId + "_head").width(inW).gap(8.0f)
       .alignItems(core::Align::CENTER)
       .content([&] {
        ui.text(labelId).text(labelText)
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto btnFold = components::button(ui, foldBtnId);
        btnFold.text(collapsed ? "展开" : "折叠")
               .size(56.0f, 24.0f).fontSize(widgets::scaledFont(style.fs, 11.0f))
               .theme(th, false);
        btnFold.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.*(F) = !(live.*(F));   // 括号必需：live.*F 会先解引用再取非
            app::requestUpdate();
        });
        btnFold.build();
    }).build();
    // 折叠时只隐藏内容区，标签行保留（用户能看到区块仍在）。
    if (!collapsed) renderContent();
}

// ── AI 快捷配置区（2026-12-10 方案 A）──
// 把 AI 引擎的 URL/Key/模型名入口放到识别页，免手抄：
//   · 服务商分段（六家，kAiProviders）：选中即回填 URL + 推荐模型名
//     （仅改 cfg 字段并落盘，不触发 requestUpdate——否则输入中的字段
//     会被下一帧 compose 覆盖）；
//   · URL / Key / 模型名输入框：写回 live.cfg 同一组字段，与设置页 AI 卡
//     互通（两处改的是同一个 config.ini 值）；
//   · Key 用 password(true) 密码回显（SDK 自带显示/隐藏切换按钮）；
//   · 整体折叠状态存 collapseAiQuick（默认展开，清空结果不重置）。
// ⚠ 元素 ID 前缀统一 "aiq_"，与设置页的 set_ai_* 不冲突。
// tipZ：ⓘ 浮层 zIndex 递减计数器（跨卡片共享，与 renderOriginalContent 同参）。
void renderAiQuickSection(eui::Ui& ui, float inW, AppState& live,
                          const RenderState& rs, int& tipZ,
                          const widgets::Style& style) {
    auto& th = style.th;
    // ── 标签行：左「── AI 快捷配置 ──」+ 右折叠按钮（与原文/译文区同构）──
    ui.row("aiq_head").width(inW).gap(8.0f)
       .alignItems(core::Align::CENTER)
       .content([&] {
        ui.text("aiq_label").text("── AI 快捷配置 ──")
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto btnFold = components::button(ui, "btn_fold_aiq");
        btnFold.text(rs.collapseAiQuick ? "展开" : "折叠")
               .size(56.0f, 24.0f).fontSize(widgets::scaledFont(style.fs, 11.0f))
               .theme(th, false);
        btnFold.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.collapseAiQuick = !(live.collapseAiQuick);
            app::requestUpdate();
        });
        btnFold.build();
    }).build();
    if (rs.collapseAiQuick) return;

    // ── 服务商分段：六家，选中回填 URL + 模型名 ──
    // 当前选中项推导：URL 命中某家预设端点 → 该家；URL 为空 → Ollama
    // （最常用本地场景，默认值直观）；其余（自定义 URL）→ 「自定义」。
    // 不持久化选中索引（cfg 无此字段）：URL 是唯一事实源，避免两处状态。
    int selIdx = static_cast<int>(kAiProviderCount) - 1;
    for (int i = 0; i < kAiProviderCount; ++i) {
        if (rs.cfg.ai_api_url == kAiProviders[i].url) { selIdx = i; break; }
    }
    std::vector<std::string> provNames;
    provNames.reserve(kAiProviderCount);
    for (int i = 0; i < kAiProviderCount; ++i) provNames.push_back(kAiProviders[i].name);
    auto segProv = components::segmented(ui, "seg_ai_provider");
    segProv.items(provNames).selected(selIdx)
           .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th);
    // 选中 → 回填 URL + 模型名（仅改字段落盘，不 requestUpdate：
    // 下一帧 compose 会用新 cfg 渲染，输入框 value 由 retained 机制同步）。
    segProv.onChange([](int i) {
        if (i < 0 || i >= kAiProviderCount) return;
        // 2026-12-11 重构：统一写入口；预设回填 URL+模型名，refresh=false
        //（与原实现一致，不主动刷新）。
        app::mutateConfigNow([i](AppState& st) {
            st.cfg.ai_api_url = kAiProviders[i].url;
            st.cfg.ai_model = kAiProviders[i].model;
        }, false);
    });
    segProv.build();

    // ── URL 输入（写回 cfg.ai_api_url，与设置页 set_ai_url 同源）──
    widgets::addInput(ui, "aiq_url", "AI API URL", live.cfg.ai_api_url,
                      style, inW, widgets::SetCtx{&live, tipZ, false},
                      "OpenAI 兼容 vision 接口地址。选服务商自动回填；自定义服务商手填。");

    // ── Key 输入（密码回显：SDK 自带显示/隐藏切换按钮）──
    // 不用 widgets::addInput（无 password 支持），手工构造 input：
    // value=cfg.ai_api_key + password(true)，onChange 写回并落盘。
    {
        ui.text("aiq_key_label").text("AI API Key")
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto inKey = components::input(ui, "aiq_key");
        inKey.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
             .value(live.cfg.ai_api_key).placeholder("本地服务留空，云端 API 填密钥")
             .password(true).theme(th);
        inKey.onChange([](const std::string& val) {
            // 2026-12-11 重构：统一写入口；refresh=false（与原实现一致）。
            app::mutateConfigNow([val](AppState& st) {
                st.cfg.ai_api_key = val;
            }, false);
        });
        inKey.build();
    }

    // ── 模型名输入（预设回填推荐值，可改）──
    widgets::addInput(ui, "aiq_model", "AI 模型名", live.cfg.ai_model,
                      style, inW, widgets::SetCtx{&live, tipZ, false},
                      "视觉模型名称（如 qwen2.5-vl、gpt-4o、glm-4v）。预设自动回填，可改。");
}

// ── 详细指标辅助格式化（2026-12-10 L2/L3）──
// fmtMb：内存峰值（MB）格式化。>=1GB 显示 x.xx GB，否则 x.0 MB；
// 0 值由调用方判（无识别阶段不显示，而不是显示 0.0 MB 误导）。
static std::string fmtMb(double mb) {
    char buf[32];
    if (mb >= 1024.0)
        std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    else
        std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
    return buf;
}

// fmtBytes：字节量格式化。>=1MB 显示 x.x MB，否则 x.x KB。
static std::string fmtBytes(double bytes) {
    char buf[32];
    if (bytes >= 1024.0 * 1024.0)
        std::snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024.0));
    else
        std::snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
    return buf;
}

} // namespace

void renderRecognizePage(eui::Ui& ui, const RenderState& rs, AppState& live,
                         const widgets::Style& style, float inW) {
    const auto& th = style.th;
    // ── 低可信度警示色：由主题系统导出（app/ui/ui_theme.*），各主题统一
    //    琥珀黄语义，用于「可信度偏低」的高亮（警示横幅文字），与 accent
    //    强调色区分，提示用户该结果需人工审核。
    //    （强调色 thAccent 本页不再使用：标题/徽章/数值已收敛为中性文字色，
    //    彩色只保留给分段选中与主按钮等交互态。）
    const auto& thWarn = style.warn;

    // ⓘ 浮层 zIndex 递减计数器（文档序越靠前的行越高，防止后行盖住前行 tooltip）
    int tipZ = 2000;
    widgets::SetCtx ctx{&live, tipZ, false};

    // ── 顶部操作条（2026-12-13 mockup A / commit D）：常显，与设置折叠解耦 ──
    // 三个输入源（截图/粘贴图片/粘贴文本）从设置卡内「识别输入」分组提升到此：
    // 设置卡经右侧开关独立折叠/展开，操作条始终可见（解掉 commit C 折叠
    // 连带收起操作按钮的副作用）。窄屏（inW < 480）退化为纯图标钮保可点。
    {
        const float btnGap = 8.0f;
        const bool compact = inW < 480.0f;
        const float btnW = compact ? 36.0f : 160.0f;
        ui.row("action_bar").width(inW).gap(btnGap).alignItems(core::Align::CENTER)
           .content([&] {
            // 三按钮各自直接触发对应输入源流程（runFlow）；忙碌禁用（rs.busy）
            // 防识别期间重复触发（runFlow 内部 g_busy.exchange 去重作双保险）。
            auto btnShot = components::button(ui, "btn_shot");
            btnShot.icon(0xF061).text(compact ? "" : "截图")
                   .size(btnW, 36.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false)
                   .disabled(rs.busy);
            btnShot.onClick([&live]() { runFlow(live, 0); });
            btnShot.build();

            auto btnPasteImg = components::button(ui, "btn_paste_img");
            btnPasteImg.icon(0xF03E).text(compact ? "" : "粘贴图片")
                   .size(btnW, 36.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false)
                   .disabled(rs.busy);
            btnPasteImg.onClick([&live]() { runFlow(live, 1); });
            btnPasteImg.build();

            auto btnPasteText = components::button(ui, "btn_paste_text");
            btnPasteText.icon(0xF0F6).text(compact ? "" : "粘贴文本")
                   .size(btnW, 36.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false)
                   .disabled(rs.busy);
            btnPasteText.onClick([&live]() { runFlow(live, 2); });
            btnPasteText.build();

            ui.row("action_bar.spacer").width(core::SizeValue::fill())
               .content([]() {}).build();
            auto btnFoldCfg = components::button(ui, "btn_fold_config");
            btnFoldCfg.text(rs.collapseConfigCard ? "识别设置 ▾" : "收起设置 ▴")
                      .size(96.0f, 28.0f).fontSize(widgets::scaledFont(style.fs, 11.0f))
                      .theme(th, false);
            btnFoldCfg.onClick([&live]() {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.collapseConfigCard = !(live.collapseConfigCard);
                app::requestUpdate();
            });
            btnFoldCfg.build();
           }).build();
    }

    // ── 设置卡主体（分组 1/3）：提为 lambda，仅设置卡展开态渲染。──
    auto cfgBody = [&]() {
        // ── 分组 1：引擎与翻译 ──
        widgets::hint(ui, "grp_engine", "引擎与翻译", style);

        // 只列出运行时真正已安装的引擎（主 zip 仅自带 onnx）。
        // 收集可用引擎索引（上界由名字表推导，增删引擎自适应）：
        constexpr int kEngineCount = static_cast<int>(sizeof(kEngineNames) / sizeof(kEngineNames[0]));
        std::vector<int> avail;
        for (int i = 0; i < kEngineCount; ++i) {
            if (engineAvailable(rs.cfg, static_cast<ocr_qf::EngineType>(i)))
                avail.push_back(i);
        }
        const int cur = static_cast<int>(rs.cfg.engine);

        if (avail.size() <= 1) {
            // 单引擎（或无引擎）→ 徽章显示当前引擎名，不再铺开分段。
            // 无可用引擎时回退显示当前配置名，避免空徽章。
            const char* name = (avail.size() == 1)
                ? kEngineNames[avail[0]]
                : kEngineNames[cur];
            // 引擎徽章降调：13px/600 中性文字色。原 14px/700 强调色在卡内
            // 形成第二个彩色焦点，与卡片标题/指标数值叠加造成观感混乱。
            ui.text("engine_badge")
               .text(std::string("当前引擎：") + name)
               .fontSize(widgets::scaledFont(style.fs, 13.0f)).fontWeight(600)
               .color(th.text)
               .horizontalAlign(core::HorizontalAlign::Left).build();
        } else {
            // 多引擎 → 仅列出已安装引擎的分段控件。
            std::vector<std::string> names;
            names.reserve(avail.size());
            for (int i : avail) names.push_back(kEngineNames[i]);
            // 当前引擎在可用列表中的下标（若当前引擎不可用则回退到第一个）
            int selIdx = 0;
            for (size_t k = 0; k < avail.size(); ++k) {
                if (avail[k] == cur) { selIdx = static_cast<int>(k); break; }
            }
            auto segEngine = components::segmented(ui, "seg_engine");
            segEngine.items(names).selected(selIdx)
                      .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th);
            segEngine.onChange([avail](int idx) {
                // 把分段下标映射回真实 EngineType
                if (idx < 0 || idx >= (int)avail.size()) return;
                const int real = avail[idx];
                // 2026-12-11 重构：统一写入口；refresh=true（引擎切换需重绘列表）。
                app::mutateConfigNow([real](AppState& st) {
                    st.cfg.engine = static_cast<ocr_qf::EngineType>(real);
                });
            });
            segEngine.build();
        }

        auto segTrans = components::segmented(ui, "seg_trans");
        segTrans.items({"mymemory", "onlineapi", "localhttp", "llamacpp"})
                 .selected(static_cast<int>(rs.cfg.translate_backend))
                 .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th);
        segTrans.onChange([](int i) {
            // 2026-12-11 重构：统一写入口；refresh=true（后端切换需重绘字段）。
            app::mutateConfigNow([i](AppState& st) {
                st.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(i);
            });
        });
        segTrans.build();

        // ── 源语言 / 目标语言：一行两列（2026-12-10 方案 A）──
        // 原纵向堆叠改为并排：卡片更矮、减少滚动。gap 8 与卡片 body 一致。
        // ⚠ 语言字段不预设回填（只有 AI 三件套有预设表），故用
        //   widgets::addInput 原语，宽度取半栏 (inW - 8)/2。
        {
            const float halfW = (inW - 8.0f) * 0.5f;
            ui.row("lang_row").width(inW).gap(8.0f)
               .content([&] {
                // 列宽固定 halfW：addInput 的标签/输入框都按 halfW 渲染，
                // 两列等宽，与 segmented 的分栏节奏一致。
                ui.column("lang_src_col").width(halfW).content([&] {
                    widgets::addInput(ui, "input_src_lang", "源语言", live.cfg.source_lang,
                                      style, halfW, ctx, "auto 表示自动检测，也可填写 zh-CN / en 等");
                }).build();
                ui.column("lang_tgt_col").width(halfW).content([&] {
                    widgets::addInput(ui, "input_target_lang", "目标语言", live.cfg.target_lang,
                                      style, halfW, ctx, "如 zh-CN，目标语言的 BCP-47 代码");
                }).build();
            }).build();
        }


        // ── AI 快捷配置（2026-12-10 方案 A，可折叠）──
        // 服务商预设（六家）选中回填 URL + 模型名；URL/Key/模型名与
        // 设置页 AI 卡共用 cfg 字段，两处互通。折叠状态 collapseAiQuick。
        renderAiQuickSection(ui, inW, live, rs, tipZ, style);
    };

    // ── 设置卡（2026-12-13 mockup A / commit D）：仅展开态渲染；
    //    卡头 = chips 状态条（引擎/翻译/AI 复核），折叠开关在顶部操作条。──
    if (!rs.collapseConfigCard) {
        auto cfgCard = components::card(ui, "card_config");
        cfgCard.width(inW).padding(widgets::kCardInset).theme(th);
        cfgCard.content([&] {
            auto col = ui.column("card_config.col")
                .width(core::SizeValue::fill()).gap(8.0f)
                .alignItems(core::Align::CENTER);
            col.content([&] {
                ui.row("cfg_head").width(inW).gap(12.0f).alignItems(core::Align::CENTER)
                   .content([&] {
                    const int curIdx = static_cast<int>(rs.cfg.engine);
                    constexpr int kTransCount = 4;
                    const char* kTransNames[kTransCount] = { "mymemory", "onlineapi", "localhttp", "llamacpp" };
                    const int transIdx = static_cast<int>(rs.cfg.translate_backend);
                    const char* transName = (transIdx >= 0 && transIdx < kTransCount)
                        ? kTransNames[transIdx] : "mymemory";
                    const auto chip = [&](const char* id, const std::string& txt) {
                        ui.text(id).text(txt)
                           .fontSize(widgets::scaledFont(style.fs, 12.0f)).fontWeight(600)
                           .color(components::theme::withOpacity(th.text, 0.85f))
                           .horizontalAlign(core::HorizontalAlign::Left).build();
                    };
                    chip("cfg_chip_engine", std::string("当前引擎 ") + kEngineNames[curIdx]);
                    chip("cfg_chip_trans", std::string("翻译 ") + transName);
                    chip("cfg_chip_ai", std::string("AI 复核 ") + (rs.cfg.ai_refine_enabled ? "开" : "关"));
                   }).build();
                cfgBody();
            });
            col.build();
        });
        cfgCard.build();
    }

    // ── 卡片 2：识别结果 ──
    // 拆分为职责单元（警示判定/横幅、按钮行、原文、译文），本 lambda 仅编排。
    // 警示判定（needReview + 分段着色依据）一次算好，横幅与原文渲染共用。
    // ── 图文对照双栏（2026-12-10 方案 B）──
    // 宽屏（inW >= 620）：左栏原图预览（40% 宽）+ 右栏结果（60% 宽）；
    // 窄屏：上下堆叠（预览在上，结果在下）。预览区无图（文本输入/取消）
    // 时整卡回退为单栏结果布局，不留空栏。
    widgets::addCard(ui, "card_result", "识别结果", style, inW, [&]() {
        const OrigWarnInfo wi = computeOrigWarn(rs);
        const bool hasShot = !rs.shotPath.empty() && rs.shotW > 0 && rs.shotH > 0;
        // 宽屏双栏判据：预览至少 240px 才值得并排（否则图太小看不清）。
        const bool twoCol = hasShot && inW >= 620.0f;
        const float gap = 12.0f;

        // 右栏内容（按钮 + 原文 + 译文；横幅已提为通栏，不再计入）
        // 抽成 lambda，两栏/单栏复用。
        auto renderRightCol = [&](float colW) {
            renderResultActions(ui, colW, live, style);
            // 原文区块：折叠状态存 AppState（collapseOrig），标签行保留、只隐藏内容区。
            renderCollapsibleBlock<&AppState::collapseOrig>(
                ui, colW, live, "lbl_orig", "── 原文 ──", "btn_fold_orig",
                rs.collapseOrig,
                [&] { renderOriginalContent(ui, colW, rs, live, wi, thWarn, style); },
                style);
            // 译文区块：同构复用，内容区为单文本。
            renderCollapsibleBlock<&AppState::collapseTrans>(
                ui, colW, live, "lbl_trans", "── 译文 ──", "btn_fold_trans",
                rs.collapseTrans,
                [&] {
                    ui.text("txt_trans")
                       .text(rs.translatedText.empty() ? "(无)" : rs.translatedText)
                       .fontSize(widgets::scaledFont(style.fs, 13.0f))
                       .width(core::SizeValue::fill())
                       .maxLines(0).wrap(true).color(th.text).build();
                },
                style);
        };

        if (!twoCol) {
            // ── 单栏（窄屏 / 无图）：预览在上（有图时），结果在下 ──
            if (hasShot) {
                renderCollapsibleBlock<&AppState::collapsePreview>(
                    ui, inW, live, "lbl_preview", "── 原图预览 ──", "btn_fold_preview",
                    rs.collapsePreview,
                    [&] { renderPreview(ui, inW, 260.0f, rs, live, thWarn, style); },
                    style);
            }
            // 单栏时横幅同样提为通栏（与双栏一致），再渲染结果。
            if (wi.needReview || rs.aiReviewedCount > 0)
                renderWarnBanner(ui, inW, rs, wi, thWarn, style);
            renderRightCol(inW);
            return;
        }

        // ── 双栏（宽屏 + 有图）：左预览 40% / 右结果 60% ──
        const float leftW = std::floor((inW - gap) * 0.4f);
        const float rightW = inW - gap - leftW;
        // ── 方案 A：横幅提为卡片顶部通栏（横跨两栏）──
        // 原实现横幅塞在右栏内部，把按钮/原文整体下移，且左栏没有对应
        // 元素，视觉上不对称（用户截图「警示横幅把内容挤下去了」）。
        // 提到双栏之上后：横幅横跨全宽、左右对称、不挤压任何一栏。
        const bool hasBanner = wi.needReview || (rs.aiReviewedCount > 0);
        if (hasBanner) renderWarnBanner(ui, inW, rs, wi, thWarn, style);

        // ── 右栏内容高度推算（底板等高的依据）──
        // EUI-NEO 布局无 STRETCH，双栏无法声明式等高；采用「量右栏 →
        // 底板显式设为 max(内容高, 右栏高)」的推算方案。
        // 右栏子项（横幅已提为通栏，不再计入）：
        //   按钮行 actionsBlockHeight + 原文区 + 译文区 + 区块间隙。
        // 原文/译文区高 = 标签行高 + 内容高 + 区块间隙；内容高按文本
        // 换行估算（与 bannerHeightFor 同一套宽度规则）。
        const float fs13 = widgets::scaledFont(style.fs, 13.0f);
        const float labelRowH = widgets::scaledFont(style.fs, 12.0f) * 1.2f + 8.0f;
        const float blockGap = 8.0f;
        // 原文内容高：编辑模式为输入框 160 + 编辑提示（renderEditHint 同口径）；
        // 否则按分段文本估算（bannerHeightFor 与 renderOriginalContent 的
        // wrap 渲染同一套宽度规则）。
        float origContentH = 0.0f;
        if (rs.editMode) {
            origContentH = 160.0f + bannerHeightFor(
                "编辑模式：直接修改下方文本，复制时将使用修正版。",
                widgets::scaledFont(style.fs, 11.0f), rightW);
        } else if (!rs.originalText.empty()) {
            origContentH = bannerHeightFor(rs.originalText, fs13, rightW);
        } else {
            origContentH = fs13 * 1.2f;      // "(无)" 占位一行
        }
        // 译文内容高。
        const std::string transBuf = rs.translatedText.empty() ? "(无)" : rs.translatedText;
        const float transContentH = bannerHeightFor(transBuf, fs13, rightW);
        // 右栏总高 = 按钮行 + (原文标签 + 原文内容 + 间隙) + (译文标签 + 译文内容 + 间隙)。
        const float rightColH = actionsBlockHeight()
            + labelRowH + origContentH + blockGap
            + labelRowH + transContentH + blockGap;

        // ── 左栏底板高度 ──
        // 图片容器高：单一来源，底板高度推算与 renderPreview 调用共用
        // （两处数字不一致会让底板与实际内容错位）。
        constexpr float kPreviewH = 300.0f;
        // 左栏面板内边距：底板比栏宽各边内缩此值，形成「卡中卡」的凹陷区。
        // 9px 是「能看出边界」与「不额外挤压图片可用宽度」的折中
        // （12px 以上会把 240px 的预览宽度吃掉近 1/10）。
        constexpr float kPaneInset = 9.0f;
        // 栏头（「── 原图预览 ──」标签行）高度：文字行高 + 与内容的间隙。
        const float paneHeaderH = widgets::scaledFont(style.fs, 12.0f) * 1.2f + 8.0f;
        // 缩放按钮行高：按钮 28 + 上下留白 6。
        constexpr float kZoomRowH = 34.0f;
        // 图片实际显示高：与 renderPreview 内的容器收缩公式一致
        // （fit=Contain 在容器内按宽高比收敛；扁图时显示高 < 容器高）。
        // 底板高度推算必须用显示高而非容器高，否则扁图时底板仍偏高、
        // 图片下方留白（用户截图左栏空档的根因之一）。
        const float paneW0 = leftW - 2.0f * kPaneInset;
        const float aspect = static_cast<float>(rs.shotW) / static_cast<float>(rs.shotH);
        const float imgDispH = std::min(kPreviewH, paneW0 / aspect);
        // 底板内容总高：内边距上下 + 栏头 + 图片显示高 + 栏内间隙 + 缩放行。
        const float paneContentH = 2.0f * kPaneInset + paneHeaderH + imgDispH + 8.0f + kZoomRowH;
        // 底板高度 = max(内容高, 右栏高)：右栏更长时底板撑满（等高），
        // 底板内容在底板内顶部对齐（column 无 mainAlign=START 时默认顶对齐）。
        const float paneH = std::max(paneContentH, rightColH);
        const float paneW = leftW - 2.0f * kPaneInset;   // 底板内可用宽

        ui.row("result_two_col").width(inW).gap(gap)
           .alignItems(core::Align::START)
           .content([&] {
            // ── 左栏：预览面板（stack 叠底板 + 内容）──
            // 双栏原本只有 12px 透明间隙，两栏在视觉上连成一片（用户反馈）。
            // 给左栏铺一块 surfaceHover 底板 + border 勾边，与卡片本体
            // （surface）形成明度差，让「图片区」与「文本区」明确分开。
            // 用 stack 而非 column 包一层：底板与内容必须同位叠放，
            // column 会让二者纵向排列（见 addCard 里 stack/col 的同类说明）。
            ui.stack("result_left").width(leftW).height(paneH)
               .content([&] {
                ui.rect("result_left.bg")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .color(th.surfaceHover)
                   .border(1.0f, th.border)
                   .radius(10.0f).build();
                ui.column("result_left.col")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .padding(kPaneInset).gap(8.0f)
                   .alignItems(core::Align::CENTER)
                   .content([&] {
                    renderCollapsibleBlock<&AppState::collapsePreview>(
                        ui, paneW, live,
                        "lbl_preview", "── 原图预览 ──", "btn_fold_preview",
                        rs.collapsePreview,
                        [&] { renderPreview(ui, paneW, kPreviewH, rs, live, thWarn, style); },
                        style);
                }).build();
            }).build();
            // 右栏：结果（固定宽度，内容自适应高度；不铺底板——它是主体内容）
            ui.column("result_right").width(rightW).gap(8.0f)
               .content([&] { renderRightCol(rightW); }).build();
        }).build();
    });

    // ── 卡片 3：性能指标（流式磁贴，宽屏 3 列 / 窄屏自动换行）──
    // 用 flow() 流式布局替代原三列 row：磁贴按可用宽度自动换行，
    // 宽屏排 3 列、窄屏（移动端）排 2 列，避免固定三列在窄屏挤瘪。
    //
    // ── 指标体系：L1 主层 + L2 引擎层 + L3 AI 明细层（2026-12-10 重构）──
    // L1 主层（默认显示，5 磁贴）：总耗时 / OCR 或 AI 识别 / AI 复核 /
    //   翻译 / 可信度。只保留「高频、决策相关」的指标。
    // L2 引擎层（折叠区，有值才显示）：引擎启动 / 二次识别 / 引擎关闭 /
    //   内存峰值。低频但排错时有用（冷启动卡顿、内存问题）。
    // L3 AI 明细层（折叠区，仅复核触发时显示）：候选/裁块/替换/变更块数、
    //   裁块/HTTP/解析三段耗时、图片字节量、复核状态。
    // 条件显隐原则：未触发的指标不占磁贴位，避免「0 ms」误导。
    widgets::addCard(ui, "card_metrics", "性能指标", style, inW, [&]() {
        const bool engineIsAi = (rs.cfg.engine == ocr_qf::EngineType::AI);
        // L1 复核磁贴：AI 主引擎时不显示（复核语义仅针对 onnx 主识别的
        // 低置信块）；onnx 引擎下复核段实际执行过（aiRefineMs>0）才出现。
        const bool showAiRefine = !engineIsAi && (rs.aiRefineMs > 0.0);
        // L1 翻译磁贴：未启用翻译时隐藏（与 doWork 的翻译分支条件一致）。
        const bool showTranslate = rs.cfg.enable_translate;
        const float gap = 10.0f;
        const float third = (inW - 2.0f * gap) / 3.0f;
        // 指标数值统一中性文字色（700 加粗已足够醒目）：强调色只保留给
        // 分段选中/主按钮等交互态（Umi-OCR 原则）。emphasize 仅决定磁贴
        // 底色（total 用 primary 蓝底突出）。
        auto tile = [&](const std::string& id, const char* label,
                        const std::string& value, bool emphasize) {
            auto t = ui.stack(id)
                .width(third).height(52.0f);
            t.content([&] {
                ui.rect(id + ".bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(emphasize ? th.primary : th.surface)
                   .radius(8.0f).build();
                ui.column(id + ".col")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .gap(2.0f).align(core::Align::CENTER, core::Align::CENTER)
                   .content([&] {
                    ui.text(id + ".label")
                       .text(label).fontSize(widgets::scaledFont(style.fs, 11.0f))
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(components::theme::withOpacity(th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Center).build();
                    ui.text(id + ".value")
                       .text(value).fontSize(widgets::scaledFont(style.fs, 15.0f)).fontWeight(700)
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(th.text)
                       .horizontalAlign(core::HorizontalAlign::Center).build();
                });
            });
            t.build();
        };
        // L1 主层磁贴：总耗时 / 主识别 / AI 复核 / 翻译 / 可信度。
        ui.flow("mgrid").width(inW).gap(gap).lineGap(gap)
           .content([&] {
                tile("m_total", "总耗时", widgets::fmtMs(rs.totalMs), true);
                // 主引擎磁贴：engine=AI 时整图识别即 AI 网络请求，标签
                // 显示「AI 识别」；onnx 引擎下保持「OCR 耗时」。
                tile("m_ocr", engineIsAi ? "AI 识别" : "OCR 耗时",
                     widgets::fmtMs(rs.ocrMs), false);
                // AI 复核磁贴（仅 onnx 引擎 + 复核段实际执行过时出现）：
                // 数值 = 复核耗时；标签带候选/替换块数。
                if (showAiRefine) {
                    std::string aiLabel = "AI 复核";
                    if (rs.aiCandidateCount > 0) {
                        aiLabel = "AI 复核 " + std::to_string(rs.aiCandidateCount)
                                + "/" + std::to_string(rs.aiReviewedCount) + " 块";
                    }
                    tile("m_ai_refine", aiLabel.c_str(),
                         widgets::fmtMs(rs.aiRefineMs), false);
                }
                // 翻译磁贴：未启用翻译时隐藏。
                if (showTranslate)
                    tile("m_trans", "翻译耗时", widgets::fmtMs(rs.translateMs), false);
                // 可信度磁贴保持正常样式（不再整体变色）：
                // 问题定位靠原文中按块着色的警示黄段，磁贴只作数值展示。
                tile("m_conf", "可信度", widgets::fmtConfidence(rs), false);
        });

        // ── L2/L3 详细指标折叠区 ──
        // 标签行「── 详细指标 ──」+ 折叠按钮，复用 renderCollapsibleBlock。
        // 折叠状态存 AppState::collapseMetrics（默认折叠）。
        renderCollapsibleBlock<&AppState::collapseMetrics>(
            ui, inW, live, "lbl_metrics_detail", "── 详细指标 ──", "btn_fold_metrics",
            rs.collapseMetrics,
            [&] {
                // ── L2 引擎层磁贴（有值才显示，避免 0ms 误导）──
                // 引擎启动：常驻复用后≈0，但有值时说明冷启动/改配置重建。
                // 二次识别：从 ocrMs 拆出，onnx 引擎 + refine 启用时有值。
                // 引擎关闭：切换引擎时出现，常驻后通常 0。
                // 内存峰值：识别阶段增量峰值（MB），文本输入路径无识别段。
                ui.flow("mgrid_l2").width(inW).gap(gap).lineGap(gap)
                   .content([&] {
                        if (rs.engineStartMs > 0.0)
                            tile("m_start", "引擎启动", widgets::fmtMs(rs.engineStartMs), false);
                        if (rs.refineMs > 0.0)
                            tile("m_refine", "二次识别", widgets::fmtMs(rs.refineMs), false);
                        if (rs.engineStopMs > 0.0)
                            tile("m_stop", "引擎关闭", widgets::fmtMs(rs.engineStopMs), false);
                        if (rs.memPeakMb > 0.0)
                            tile("m_mem", "内存峰值", fmtMb(rs.memPeakMb), false);
                });

                // ── L3 AI 复核明细（仅复核触发时显示）──
                // 文本块形式：候选/裁块/替换/变更块数、三段耗时、图片字节量。
                // 与状态栏的「AI 复核 N 块」同源，但更细：候选是筛选结果、
                // 裁块是实际编码进请求的、替换是模型认为有文字的、变更是
                // 与 onnx 原文不同的（复核真实产出）。
                if (showAiRefine) {
                    const float fs12 = widgets::scaledFont(style.fs, 12.0f);
                    const auto dim = components::theme::withOpacity(th.text, 0.72f);
                    ui.column("ai_detail").width(core::SizeValue::fill()).gap(4.0f)
                       .content([&] {
                        // 块数统计行
                        ui.text("ai_detail_counts")
                           .text("候选 " + std::to_string(rs.aiCandidateCount)
                                 + " · 裁块 " + std::to_string(rs.aiReqCount)
                                 + " · 替换 " + std::to_string(rs.aiReviewedCount)
                                 + " · 变更 " + std::to_string(rs.aiChangedCount))
                           .fontSize(fs12).width(core::SizeValue::fill())
                           .color(dim).build();
                        // 三段耗时行
                        ui.text("ai_detail_time")
                           .text("裁块 " + widgets::fmtMs(rs.aiCropMs)
                                 + " · HTTP " + widgets::fmtMs(rs.aiHttpMs)
                                 + " · 解析 " + widgets::fmtMs(rs.aiParseMs))
                           .fontSize(fs12).width(core::SizeValue::fill())
                           .color(dim).build();
                        // 图片字节量行
                        ui.text("ai_detail_bytes")
                           .text("裁块图片 " + fmtBytes(rs.aiCropsBytes))
                           .fontSize(fs12).width(core::SizeValue::fill())
                           .color(dim).build();
                    }).build();
                }
            },
            style);
    });
}

} // namespace app
