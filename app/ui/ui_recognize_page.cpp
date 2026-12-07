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
#include <string>
#include <vector>

namespace app {

void renderRecognizePage(eui::Ui& ui, const RenderState& rs, AppState& live,
                         const widgets::Style& style, float inW) {
    const auto& th = style.th;
    const auto thAccent = style.thAccent;
    // ── 低可信度警示色：琥珀黄。用于「可信度偏低」的高亮（警示横幅文字），
    //    与 thAccent 蓝色强调区分，提示用户该结果需人工审核。
    const auto thWarn = components::theme::color(255.0f / 255.0f, 193.0f / 255.0f, 7.0f / 255.0f);

    // ⓘ 浮层 zIndex 递减计数器（文档序越靠前的行越高，防止后行盖住前行 tooltip）
    int tipZ = 2000;
    widgets::SetCtx ctx{&live, tipZ, false};

    // ── 卡片 1：识别配置 ──
    widgets::addCard(ui, "card_config", "识别配置", style, inW, [&]() {
        // 只列出运行时真正已安装的引擎（主 zip 仅自带 onnx）。
        // 收集可用引擎索引：
        std::vector<int> avail;
        for (int i = 0; i < 4; ++i) {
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
            ui.text("engine_badge")
               .text(std::string("当前引擎：") + name)
               .fontSize(widgets::scaledFont(style.fs, 14.0f)).fontWeight(700)
               .color(thAccent)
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
    });

    // ── 卡片 2：截图选项 ──
    widgets::addCard(ui, "card_run", "截图选项", style, inW, [&]() {
        // 三个按钮各自直接触发对应输入源流程（runFlow）。
        // 输入按钮统一用中性色（surface，theme(th,false)），
        // 与下方蓝色（primary）复制按钮形成视觉对比。
        auto btnShot = components::button(ui, "btn_shot");
        btnShot.icon(0xF061).text("截图")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false);
        btnShot.onClick([&live]() { runFlow(live, 0); });
        btnShot.build();

        auto btnPasteImg = components::button(ui, "btn_paste_img");
        btnPasteImg.icon(0xF03E).text("粘贴")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false);
        btnPasteImg.onClick([&live]() { runFlow(live, 1); });
        btnPasteImg.build();

        auto btnPasteText = components::button(ui, "btn_paste_text");
        btnPasteText.icon(0xF0F6).text("粘贴")
               .size(inW, 48.0f).fontSize(widgets::scaledFont(style.fs, 16.0f)).theme(th, false);
        btnPasteText.onClick([&live]() { runFlow(live, 2); });
        btnPasteText.build();

        widgets::hint(ui, "hint_rec",
                      "截图：弹出全屏选择层，左键单击取窗口/元素或长按拖拽框选，Esc/右键取消。粘贴：读取剪贴板中的图片/文字。",
                      style);
    });

    // ── 需审核标志：OCR 平均可信度低于阈值、或存在疑似 l/1 混淆块。
    //    仅用于结果卡片顶部警示横幅（概览提示）；原文与磁贴不再整体变色，
    //    问题定位由原文中「按块着色」的警示黄段承担。
    const bool needReview = rs.hasConfidence && (rs.lowConfidence || rs.lOneSuspect);

    // ── 卡片 3：结果 ──
    widgets::addCard(ui, "card_result", "识别结果", style, inW, [&]() {
        // ── 需审核警示横幅：置顶黄色提示，提醒用户结果可靠性不足、需人工审核。
        //    文案与实际标黄范围对齐：仅当存在具体可疑块时才提示「已标黄」。
        if (needReview) {
            // 是否存在具体问题块（块级低置信度或 l/1 嫌疑）
            bool hasBlockIssue = false;
            if (rs.hasConfidence && !rs.segs.empty()) {
                for (const auto& b : rs.blocks)
                    if (b.confidence < kBlockLowConfidenceThreshold ||
                        ocr_qf::looksLikeOneForEll(b.text)) { hasBlockIssue = true; break; }
            }
            char warnBuf[112];
            if (rs.lOneSuspect && !rs.lowConfidence) {
                std::snprintf(warnBuf, sizeof(warnBuf),
                              "⚠ 检测到疑似 l/1 混淆（如 1 误识为 l），问题处已标黄，建议人工核对");
            } else if (rs.lOneSuspect && rs.lowConfidence) {
                std::snprintf(warnBuf, sizeof(warnBuf),
                              "⚠ 可信度较低（%.0f%%）且疑似 l/1 混淆，问题处已标黄，建议人工核对",
                              rs.confidence * 100.0);
            } else if (hasBlockIssue) {
                std::snprintf(warnBuf, sizeof(warnBuf),
                              "⚠ 部分行可信度较低，问题行已标黄，建议人工核对");
            } else {
                std::snprintf(warnBuf, sizeof(warnBuf),
                              "⚠ 识别可信度较低（%.0f%%），结果可能有误，建议人工核对",
                              rs.confidence * 100.0);
            }
            ui.stack("warn_conf_row").width(inW).height(34.0f)
               .content([&] {
                // 底色垫底（rect 填满），文字叠放其上居中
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
        }

        // 复制/清空按钮放在卡片最上方，避免 OCR/译文很长时按钮被推到底部、需要滚动很久才能点到。
        // 三个按钮水平并排（row），节省垂直空间。
        // 复制按钮用主题强调色（primary，蓝色）；清空为中性主题，与其区分。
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
                live.translationOk = false;
                live.engineStartMs = 0.0;
                live.ocrMs = 0.0;
                live.engineStopMs = 0.0;
                live.translateMs = 0.0;
                live.totalMs = 0.0;
                live.collapseOrig = false;
                live.collapseTrans = false;
                live.status = "已清空识别结果";
                app::requestUpdate();
            });
            btnClear.build();
        }).build();

        // ── 问题块判定（与顶部横幅同源）：块级低置信度 或 l/1 混淆嫌疑。
        //    仅用于原文分段渲染的「按块着色」：问题块段警示黄，其余正常色。
        auto blockIsSuspicious = [&](const ocr_qf::OcrBlock& b) {
            return b.confidence < kBlockLowConfidenceThreshold ||
                   ocr_qf::looksLikeOneForEll(b.text);
        };
        const bool hasSegs = rs.hasConfidence && !rs.segs.empty() &&
                             rs.segs.size() == rs.blocks.size();
        bool anySuspicious = false;
        if (hasSegs) {
            for (size_t i = 0; i < rs.segs.size(); ++i) {
                const int bi = rs.segs[i].blockIndex;
                if (bi >= 0 && bi < static_cast<int>(rs.blocks.size()) &&
                    blockIsSuspicious(rs.blocks[bi])) { anySuspicious = true; break; }
            }
        }

        // ── 原文区块：标签行（含折叠按钮）+ 内容区 ──
        // 折叠状态存 AppState（collapseOrig），点击标签行右侧按钮切换；
        // 折叠时只隐藏内容区，标签行保留（用户能看到「原文」仍在）。
        {
            const float fs13 = widgets::scaledFont(style.fs, 13.0f);
            // 标签行：左「── 原文 ──」+ 右折叠按钮（row 内水平排列）。
            ui.row("orig_head").width(inW).gap(8.0f)
               .alignItems(core::Align::CENTER)
               .content([&] {
                ui.text("lbl_orig").text("── 原文 ──")
                   .fontSize(widgets::scaledFont(style.fs, 12.0f))
                   .color(components::theme::withOpacity(th.text, 0.72f))
                   .horizontalAlign(core::HorizontalAlign::Left).build();
                auto btnFold = components::button(ui, "btn_fold_orig");
                btnFold.text(rs.collapseOrig ? "展开" : "折叠")
                       .size(56.0f, 24.0f).fontSize(widgets::scaledFont(style.fs, 11.0f))
                       .theme(th, false);
                btnFold.onClick([&live]() {
                    std::lock_guard<std::mutex> lock(g_stateMtx);
                    live.collapseOrig = !live.collapseOrig;
                    app::requestUpdate();
                });
                btnFold.build();
            }).build();

            if (!rs.collapseOrig) {
                if (rs.originalText.empty()) {
                    ui.text("txt_orig").text("(无)")
                       .fontSize(fs13).width(core::SizeValue::fill())
                       .maxLines(0).wrap(true).color(th.text).build();
                } else if (hasSegs && anySuspicious) {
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
                               .color(suspect ? thWarn : th.text).build();
                        }
                    }).build();
                } else {
                    // 无可疑块（或无分段信息）：整体正常色，不做任何变色。
                    ui.text("txt_orig")
                       .text(rs.originalText)
                       .fontSize(fs13).width(core::SizeValue::fill())
                       .maxLines(0).wrap(true).color(th.text).build();
                }
            }
        }

        // ── 译文区块：标签行（含折叠按钮）+ 内容区 ──
        {
            ui.row("trans_head").width(inW).gap(8.0f)
               .alignItems(core::Align::CENTER)
               .content([&] {
                ui.text("lbl_trans").text("── 译文 ──")
                   .fontSize(widgets::scaledFont(style.fs, 12.0f))
                   .color(components::theme::withOpacity(th.text, 0.72f))
                   .horizontalAlign(core::HorizontalAlign::Left).build();
                auto btnFold = components::button(ui, "btn_fold_trans");
                btnFold.text(rs.collapseTrans ? "展开" : "折叠")
                       .size(56.0f, 24.0f).fontSize(widgets::scaledFont(style.fs, 11.0f))
                       .theme(th, false);
                btnFold.onClick([&live]() {
                    std::lock_guard<std::mutex> lock(g_stateMtx);
                    live.collapseTrans = !live.collapseTrans;
                    app::requestUpdate();
                });
                btnFold.build();
            }).build();

            if (!rs.collapseTrans) {
                ui.text("txt_trans")
                   .text(rs.translatedText.empty() ? "(无)" : rs.translatedText)
                   .fontSize(widgets::scaledFont(style.fs, 13.0f))
                   .width(core::SizeValue::fill())
                   .maxLines(0).wrap(true).color(th.text).build();
            }
        }
    });

    // ── 卡片 4：性能指标（2×2 磁贴）──
    widgets::addCard(ui, "card_metrics", "性能指标", style, inW, [&]() {
        const float gap = 10.0f;
        const float third = (inW - 2.0f * gap) / 3.0f;
        // valueColorOverride：非空则用它渲染数值（如低可信度用警示黄），
        // 否则按 emphasize 决定（强调=白字，普通=蓝强调字）。
        auto tile = [&](const std::string& id, const char* label,
                        const std::string& value, bool emphasize,
                        const core::Color* valueColorOverride = nullptr) {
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
                    const core::Color valColor = valueColorOverride
                        ? *valueColorOverride
                        : (emphasize ? th.text : thAccent);
                    ui.text(id + ".value")
                       .text(value).fontSize(widgets::scaledFont(style.fs, 15.0f)).fontWeight(700)
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(valColor)
                       .horizontalAlign(core::HorizontalAlign::Center).build();
                });
            });
            t.build();
        };
        ui.row("mgrid").width(inW).gap(gap).alignItems(core::Align::CENTER)
           .content([&] {
            ui.column("mcol_1").width(third).gap(gap)
               .alignItems(core::Align::CENTER).content([&] {
                    tile("m_start", "引擎启动", widgets::fmtMs(rs.engineStartMs), false);
                    // 可信度磁贴保持正常样式（不再整体变色）：
                    // 问题定位靠原文中按块着色的警示黄段，磁贴只作数值展示。
                    tile("m_conf", "可信度", widgets::fmtConfidence(rs), false);
                });
            ui.column("mcol_2").width(third).gap(gap)
               .alignItems(core::Align::CENTER).content([&] {
                    tile("m_ocr", "OCR 耗时", widgets::fmtMs(rs.ocrMs), false);
                    tile("m_trans", "翻译耗时", widgets::fmtMs(rs.translateMs), false);
                });
            ui.column("mcol_3").width(third).gap(gap)
               .alignItems(core::Align::CENTER).content([&] {
                    tile("m_stop", "引擎关闭", widgets::fmtMs(rs.engineStopMs), false);
                    tile("m_total", "总耗时", widgets::fmtMs(rs.totalMs), true);
                });
        });
    });
}

} // namespace app