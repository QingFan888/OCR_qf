// ─────────────────────────────────────────────────────────────────────────────
// ui_recognize_page.cpp — 识别页渲染实现。声明见 ui_recognize_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==0 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_recognize_page.hpp"
#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "core/text_fix.hpp"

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

// 区块 1：需审核警示横幅（置顶黄色提示）。底色 rect 垫底 + 文字叠放居中。
// aiReviewedCount > 0 时额外渲染一条「AI 复核」横幅（蓝色系，与黄色
// 警示区分：复核是「已处理但需核对」，警示是「结果可疑」）。
void renderWarnBanner(eui::Ui& ui, float inW, const RenderState& rs,
                      const OrigWarnInfo& info, const core::Color& thWarn,
                      const widgets::Style& style) {
    const std::string warnBuf = buildWarnText(rs, info);
    ui.stack("warn_conf_row").width(inW).height(34.0f)
       .content([&] {
        ui.rect("warn_conf_bg")
           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
           .color(components::theme::withAlpha(thWarn, 0.16f))
           .radius(8.0f).build();
        ui.text("warn_conf_txt")
           .text(warnBuf).fontSize(widgets::scaledFont(style.fs, 13.0f)).fontWeight(700)
           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
           .wrap(true)
           .color(thWarn)
           .horizontalAlign(core::HorizontalAlign::Center)
           .verticalAlign(core::VerticalAlign::Center).build();
    }).build();
    // AI 复核横幅：仅当本次有复核块时渲染。用主题主色（primary）而非
    // 警示黄——复核块已被替换，语义是「已处理、请核对」，不是「可疑」。
    if (rs.aiReviewedCount > 0) {
        const std::string aiBuf = buildAiReviewText(rs.aiReviewedCount);
        const core::Color thPrimary = style.th.primary;
        ui.stack("warn_ai_row").width(inW).height(34.0f)
           .content([&] {
            ui.rect("warn_ai_bg")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .color(components::theme::withAlpha(thPrimary, 0.14f))
               .radius(8.0f).build();
            ui.text("warn_ai_txt")
               .text(aiBuf).fontSize(widgets::scaledFont(style.fs, 13.0f)).fontWeight(700)
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .wrap(true)
               .color(thPrimary)
               .horizontalAlign(core::HorizontalAlign::Center)
               .verticalAlign(core::VerticalAlign::Center).build();
        }).build();
    }
}

// 区块 2：复制/清空三按钮行。放在卡片最上方，避免结果很长时按钮被推到底部。
// 复制按钮用强调色（primary），清空为中性色，形成视觉区分。
void renderResultActions(eui::Ui& ui, float inW, AppState& live,
                         const widgets::Style& style) {
    const auto& th = style.th;
    const float btnGap = 8.0f;
    const float thirdW = (inW - 2.0f * btnGap) / 3.0f;

    ui.row("btn_copy_row").width(inW).gap(btnGap)
       .content([&] {
        auto btnCopyOcr = components::button(ui, "btn_copy_ocr");
        btnCopyOcr.icon(0xF0C5).text("复制OCR内容")
               .size(thirdW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true);
        btnCopyOcr.onClick([&live]() {
            std::string text;
            {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                text = live.originalText;
            }
            if (!text.empty()) {
                setClipboardText(text);
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.status = "OCR 内容已复制到剪贴板";
                app::requestUpdate();
            }
        });
        btnCopyOcr.build();

        auto btnCopyTrans = components::button(ui, "btn_copy_trans");
        btnCopyTrans.icon(0xF0C5).text("复制翻译")
               .size(thirdW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true);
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

        // 清空：清除当前显示的所有识别结果内容（原文/译文/块/分段/
        // 可信度/警示标志/性能磁贴），并重置折叠状态。性能磁贴归零后
        // 显示 "—"（fmtMs/fmtConfidence 对 0 值的行为见其实现）。
        auto btnClear = components::button(ui, "btn_clear");
        btnClear.icon(0xF1F8).text("清空")
               .size(thirdW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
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
            // collapseMetrics 不重置：折叠状态是用户的阅读偏好，与结果
            // 内容无关（区别于 collapseOrig/Trans 的「结果清空即复位」）。
            live.status = "已清空识别结果";
            app::requestUpdate();
        });
        btnClear.build();
    }).build();
}

// 原文内容区（三分支）：空占位 / 分段着色（问题块段警示黄）/ 整体正常色。
void renderOriginalContent(eui::Ui& ui, [[maybe_unused]] float inW, const RenderState& rs,
                           const OrigWarnInfo& info, const core::Color& thWarn,
                           const widgets::Style& style) {
    const float fs13 = widgets::scaledFont(style.fs, 13.0f);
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
                ui.text("orig_seg_" + std::to_string(i))
                   .text(rs.segs[i].text)
                   .fontSize(fs13)
                   .width(core::SizeValue::fill())
                   .maxLines(0).wrap(true)
                   .color(suspect ? thWarn : style.th.text).build();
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

    // ── 卡片 1：识别配置与操作（原「识别配置」+「截图选项」两卡合并）──
    // 配置（引擎/翻译后端/语言）与操作（截图/粘贴）同属「识别前准备」，
    // 合并为单卡减少卡片数量与垂直留白；卡内用分组标题分隔两个功能区。
    widgets::addCard(ui, "card_config", "识别配置与操作", style, inW, [&]() {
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
            segEngine.onChange([&live, avail](int idx) {
                // 把分段下标映射回真实 EngineType
                if (idx < 0 || idx >= (int)avail.size()) return;
                const int real = avail[idx];
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.engine = static_cast<ocr_qf::EngineType>(real);
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            });
            segEngine.build();
        }

        auto segTrans = components::segmented(ui, "seg_trans");
        segTrans.items({"mymemory", "onlineapi", "localhttp", "llamacpp"})
                 .selected(static_cast<int>(rs.cfg.translate_backend))
                 .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th);
        segTrans.onChange([&live](int idx) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(idx);
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        segTrans.build();

        widgets::addInput(ui, "input_src_lang", "源语言", live.cfg.source_lang,
                          style, inW, ctx, "auto 表示自动检测，也可填写 zh-CN / en 等");
        widgets::addInput(ui, "input_target_lang", "目标语言", live.cfg.target_lang,
                          style, inW, ctx, "如 zh-CN，目标语言的 BCP-47 代码");

        // ── 分组 2：识别输入（原「截图选项」卡）──
        widgets::hint(ui, "grp_input", "识别输入", style);
        // 三个按钮各自直接触发对应输入源流程（runFlow）。
        // 输入按钮统一用中性色（surface，theme(th,false)），
        // 与下方蓝色（primary）复制按钮形成视觉对比。
        // ── 忙碌禁用（2026-12-08）──
        // 识别进行中（rs.busy）时三个按钮禁用：识别耗时可达数秒（引擎冷启动、
        // 大图），期间禁用按钮给出明确视觉反馈，同时杜绝重复触发入口。
        // runFlow 内部 g_busy.exchange 去重逻辑保留，作双保险。
        auto btnShot = components::button(ui, "btn_shot");
        btnShot.icon(0xF061).text("截图")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false)
               .disabled(rs.busy);
        btnShot.onClick([&live]() { runFlow(live, 0); });
        btnShot.build();

        auto btnPasteImg = components::button(ui, "btn_paste_img");
        btnPasteImg.icon(0xF03E).text("粘贴")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false)
               .disabled(rs.busy);
        btnPasteImg.onClick([&live]() { runFlow(live, 1); });
        btnPasteImg.build();

        auto btnPasteText = components::button(ui, "btn_paste_text");
        btnPasteText.icon(0xF0F6).text("粘贴")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false)
               .disabled(rs.busy);
        btnPasteText.onClick([&live]() { runFlow(live, 2); });
        btnPasteText.build();

        widgets::hint(ui, "hint_rec",
                      "截图：弹出全屏选择层，左键单击取窗口/元素或长按拖拽框选，Esc/右键取消。粘贴：读取剪贴板中的图片/文字。",
                      style);
    });

    // ── 卡片 2：识别结果 ──
    // 拆分为四个职责单元（警示判定/横幅、按钮行、原文、译文），本 lambda 仅编排。
    // 警示判定（needReview + 分段着色依据）一次算好，横幅与原文渲染共用。
    widgets::addCard(ui, "card_result", "识别结果", style, inW, [&]() {
        const OrigWarnInfo wi = computeOrigWarn(rs);
        if (wi.needReview) renderWarnBanner(ui, inW, rs, wi, thWarn, style);
        // AI 复核横幅：复核块存在但无「需审核」条件时（如复核后均值回升），
        // 警示横幅不出现，复核提示仍须单独渲染。
        else if (rs.aiReviewedCount > 0) renderWarnBanner(ui, inW, rs, wi, thWarn, style);
        renderResultActions(ui, inW, live, style);
        // 原文区块：折叠状态存 AppState（collapseOrig），标签行保留、只隐藏内容区。
        renderCollapsibleBlock<&AppState::collapseOrig>(
            ui, inW, live, "lbl_orig", "── 原文 ──", "btn_fold_orig",
            rs.collapseOrig,
            [&] { renderOriginalContent(ui, inW, rs, wi, thWarn, style); },
            style);
        // 译文区块：同构复用，内容区为单文本。
        renderCollapsibleBlock<&AppState::collapseTrans>(
            ui, inW, live, "lbl_trans", "── 译文 ──", "btn_fold_trans",
            rs.collapseTrans,
            [&] {
                ui.text("txt_trans")
                   .text(rs.translatedText.empty() ? "(无)" : rs.translatedText)
                   .fontSize(widgets::scaledFont(style.fs, 13.0f))
                   .width(core::SizeValue::fill())
                   .maxLines(0).wrap(true).color(th.text).build();
            },
            style);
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