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

// 区块 2：复制/清空/编辑按钮行。放在卡片最上方，避免结果很长时按钮被推到底部。
// 复制按钮用强调色（primary），清空/编辑为中性色，形成视觉区分。
// ── 轻量编辑（2026-12-10 方案 C 吸收）──
// 「编辑」按钮切换 editMode：进入后原文区变可编辑输入框（editedText 缓冲），
// 「复制OCR内容」按钮在有修正时变为「复制修正版」并复制 editedText。
void renderResultActions(eui::Ui& ui, float inW, AppState& live,
                         const widgets::Style& style) {
    const auto& th = style.th;
    const float btnGap = 8.0f;
    // 四按钮行：复制OCR / 复制翻译 / 编辑 / 清空（等宽四列）。
    const float quadW = (inW - 3.0f * btnGap) / 4.0f;

    ui.row("btn_copy_row").width(inW).gap(btnGap)
       .content([&] {
        auto btnCopyOcr = components::button(ui, "btn_copy_ocr");
        // 有修正时按钮文案变「复制修正版」，复制 editedText（用户改过的版本）。
        const bool hasEdits = live.hasEdits;
        btnCopyOcr.icon(0xF0C5).text(hasEdits ? "复制修正版" : "复制OCR内容")
               .size(quadW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true);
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
        btnCopyTrans.icon(0xF0C5).text("复制翻译")
               .size(quadW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true);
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
        btnEdit.icon(0xF044).text(live.editMode ? "退出编辑" : "编辑")
               .size(quadW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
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
        btnClear.icon(0xF1F8).text("清空")
               .size(quadW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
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
void renderOriginalContent(eui::Ui& ui, [[maybe_unused]] float inW, const RenderState& rs,
                           AppState& live, const OrigWarnInfo& info,
                           const core::Color& thWarn, const widgets::Style& style) {
    const float fs13 = widgets::scaledFont(style.fs, 13.0f);
    // ── 编辑模式：可编辑 multiline 输入框 ──
    // 输入框绑 editedText（独立缓冲，避免每帧被 originalText 回写覆盖——
    // 见 eui-neo-gui-app 技能「input 内部缓冲独立于应用 state」的坑）。
    if (rs.editMode) {
        ui.text("txt_edit_hint")
           .text("编辑模式：直接修改下方文本，复制时将使用修正版。")
           .fontSize(widgets::scaledFont(style.fs, 11.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(style.th.text, 0.72f)).build();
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

    const PreviewRect pr = computePreviewRect(rs.shotW, rs.shotH, imgW, imgH, rs.previewScale);

    // ── 图片容器：固定高度，图片 fit=Contain 居中，overflow 裁剪超出手动缩放 ──
    ui.stack("preview_img").width(imgW).height(imgH)
       .content([&] {
        ui.image("preview_img_src")
           .source(rs.shotPath)
           .width(core::SizeValue::fill()).height(core::SizeValue::fill())
           .fit(eui::ImageFit::Contain).build();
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
    const float btnW = 40.0f;
    ui.row("preview_zoom_row").width(imgW).gap(6.0f).alignItems(core::Align::CENTER)
       .content([&] {
        // 缩小：scale 减小（下限 kPreviewMinScale）
        auto btnMinus = components::button(ui, "btn_zoom_out");
        btnMinus.text("−").size(btnW, 28.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
        btnMinus.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = std::max(kPreviewMinScale, live.previewScale * 0.8f);
            live.previewMode = 1;
            app::requestUpdate();
        });
        btnMinus.build();
        // 放大：scale 增大（上限 kPreviewMaxScale）
        auto btnPlus = components::button(ui, "btn_zoom_in");
        btnPlus.text("+").size(btnW, 28.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, false);
        btnPlus.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = std::min(kPreviewMaxScale, live.previewScale * 1.25f);
            live.previewMode = 1;
            app::requestUpdate();
        });
        btnPlus.build();
        // 适应：回 1.0（适应容器）
        auto btnFit = components::button(ui, "btn_zoom_fit");
        btnFit.text("适应").size(52.0f, 28.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th, false);
        btnFit.onClick([&live]() {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.previewScale = 1.0f;
            live.previewMode = 0;
            app::requestUpdate();
        });
        btnFit.build();
        // 复位：scale=1 且取消选中
        auto btnReset = components::button(ui, "btn_zoom_reset");
        btnReset.text("复位").size(52.0f, 28.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th, false);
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
           .fontSize(widgets::scaledFont(style.fs, 11.0f))
           .color(components::theme::withOpacity(th.text, 0.72f))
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

        // 右栏内容（横幅 + 按钮 + 原文 + 译文）抽成 lambda，两栏/单栏复用。
        auto renderRightCol = [&](float colW) {
            if (wi.needReview) renderWarnBanner(ui, colW, rs, wi, thWarn, style);
            // AI 复核横幅：复核块存在但无「需审核」条件时（如复核后均值回升），
            // 警示横幅不出现，复核提示仍须单独渲染。
            else if (rs.aiReviewedCount > 0) renderWarnBanner(ui, colW, rs, wi, thWarn, style);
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
            renderRightCol(inW);
            return;
        }

        // ── 双栏（宽屏 + 有图）：左预览 40% / 右结果 60% ──
        const float leftW = std::floor((inW - gap) * 0.4f);
        const float rightW = inW - gap - leftW;
        ui.row("result_two_col").width(inW).gap(gap)
           .alignItems(core::Align::START)
           .content([&] {
            // 左栏：预览（折叠状态存 collapsePreview）
            ui.column("result_left").width(leftW).gap(8.0f)
               .content([&] {
                renderCollapsibleBlock<&AppState::collapsePreview>(
                    ui, leftW, live, "lbl_preview", "── 原图预览 ──", "btn_fold_preview",
                    rs.collapsePreview,
                    [&] { renderPreview(ui, leftW, 300.0f, rs, live, thWarn, style); },
                    style);
            }).build();
            // 右栏：结果（固定宽度，内容自适应高度）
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