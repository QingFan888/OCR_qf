// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.cpp — 设置页渲染实现。声明见 ui_settings_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==1 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_settings_page.hpp"
#include "app/ui/ui_flow.hpp"     // restartApp（设置页「重启」按钮）
#include "app/ui/ui_theme.hpp"    // 主题系统（「界面」卡主题切换）
#include "config/app_config.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

namespace app {

void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW) {
    const auto& th = style.th;

    // ⓘ 浮层 zIndex 递减计数器（文档序越靠前的行越高，防止后行盖住前行 tooltip）
    int tipZ = 2000;
    widgets::SetCtx ctx{&live, tipZ, false};

    widgets::hint(ui, "hint_settings", "所有修改自动保存到 config.ini，下次启动自动恢复。", style);

    // ── 卡片：界面 ──
    widgets::addCard(ui, "card_ui", "界面", style, inW, [&]() {
        // ── 界面主题切换（语义化主题系统，app/ui/ui_theme.*）──
        // 6 套主流配色（蓝/绿/紫/橙/红/深色），切换即时生效（写 cfg +
        // requestUpdate，下一帧 compose 按新主题重绘）。只改颜色，
        // 不触碰布局与交互。
        {
            char themeLabel[48];
            std::snprintf(themeLabel, sizeof(themeLabel), "界面主题：%s",
                          rs.cfg.ui_theme.c_str());
            ui.text("theme_label").text(themeLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
               .width(core::SizeValue::fill()).wrap(true)
               .color(components::theme::withOpacity(th.text, 0.72f))
               .horizontalAlign(core::HorizontalAlign::Left).build();

            // 主题分段控件：标签取 uiThemeNames（顺序即 UiThemeName 枚举），
            // 选中下标由 cfg.ui_theme 反查（非法值回落 Blue）。
            int nameCount = 0;
            const char* const* names = uiThemeNames(nameCount);
            int selIdx = 0;
            {
                UiThemeName cur = UiThemeName::Blue;
                if (uiThemeNameFromStr(rs.cfg.ui_theme, cur))
                    selIdx = static_cast<int>(cur);
            }
            std::vector<std::string> items;
            items.reserve(nameCount);
            for (int i = 0; i < nameCount; ++i) items.emplace_back(names[i]);
            auto segTheme = components::segmented(ui, "seg_theme");
            segTheme.items(items).selected(selIdx)
                    .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th);
            segTheme.onChange([&live](int idx) {
                if (idx < 0 || idx >= static_cast<int>(UiThemeName::Count)) return;
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.ui_theme = uiThemeNameToStr(static_cast<UiThemeName>(idx));
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            });
            segTheme.build();
        }

        char fsLabel[48];
        std::snprintf(fsLabel, sizeof(fsLabel), "当前字号：%g px（应用于全界面文本）",
                      rs.cfg.font_size);
        ui.text("fontsize_label").text(fsLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto fsSlider = components::slider(ui, "slider_fontsize");
        fsSlider.value(rs.cfg.font_size)
                .range(10.0f, 40.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        fsSlider.onChange([&live](float v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.font_size = v;
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        fsSlider.build();

        // ── 关闭时最小化到系统托盘 ──
        // 开启：点窗口「X」缩进托盘（驻留通知区域），仅托盘右键「退出」才真正退出；
        // 关闭：点「X」直接退出。注意：SDK 在启动时读取该值决定是否创建托盘，
        // 因此改动在「下次启动」生效（本提示让用户知悉）。
        widgets::addCheckboxWithTip(ui, "chk_tray_on_close", "关闭时最小化到系统托盘",
            rs.cfg.tray_on_close,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.tray_on_close = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "开启后点「X」缩进托盘驻留，仅托盘右键「退出」才退出；开关在下次启动时生效。",
            style, inW, tipZ);
    });

    // ── 卡片：识别后行为 ──
    // 集中「识别完成后」的联动行为：自动复制 + 复制成功提示弹窗。
    // 这些选项彼此强关联（弹窗只在自动复制开启且为 OCR 源时弹出），
    // 从原「翻译参数」卡（自动复制）与「界面」卡（弹窗滑块）归并到同一卡，
    // 使设置层级与功能归类一致：识别 → 复制 → 提示，一条链路一处配置。
    widgets::addCard(ui, "card_after_recognize", "识别后行为", style, inW, [&]() {
        // 1) 识别后自动复制（从「翻译参数」卡移入）
        widgets::addCheckboxWithTip(ui, "chk_auto_copy", "识别后自动复制", rs.cfg.auto_copy,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.auto_copy = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "识别完成后自动复制到剪贴板：翻译有效则复制译文，否则复制原文。",
            style, inW, tipZ);

        // 2) 识别成功提示弹窗总开关（新增）：开启保持原有自动弹出逻辑，
        //    关闭则不再弹出。仅在「识别后自动复制」开启且为 OCR 源（截图/
        //    剪贴板图，非文字粘贴）时才有意义。
        widgets::addCheckboxWithTip(ui, "chk_toast_enabled", "复制成功提示弹窗", rs.cfg.toast_enabled,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.toast_enabled = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "开启后，识别并自动复制成功时弹出提示框（显示已复制内容与时长）；"
            "关闭则不再弹出。仅在「识别后自动复制」开启且为截图/剪贴板图时生效。",
            style, inW, tipZ);

        // 3) 提示弹窗持续时长（从「界面」卡移入）
        char toastDurLabel[64];
        std::snprintf(toastDurLabel, sizeof(toastDurLabel),
                      "提示弹窗持续时长：%g 秒（最小 0.5 秒，0 = 不弹）", rs.cfg.toast_duration_sec);
        ui.text("toast_dur_label").text(toastDurLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastDurSlider = components::slider(ui, "slider_toast_dur");
        toastDurSlider.value(rs.cfg.toast_duration_sec)
                .range(0.0f, 10.0f)
                .step(0.5f)
                .size(inW, 28.0f).theme(th);
        toastDurSlider.onChange([&live](float v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_duration_sec = v;
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastDurSlider.build();

        // 4) 提示弹窗第一行字号（从「界面」卡移入）
        char toastFs1Label[64];
        std::snprintf(toastFs1Label, sizeof(toastFs1Label),
                      "提示弹窗第一行字号：%g px（已复制提示）", rs.cfg.toast_font_size_line1);
        ui.text("toast_fs1_label").text(toastFs1Label).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastFs1Slider = components::slider(ui, "slider_toast_fs1");
        toastFs1Slider.value(rs.cfg.toast_font_size_line1)
                .range(8.0f, 48.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        toastFs1Slider.onChange([&live](float v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_font_size_line1 = v;
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastFs1Slider.build();

        // 5) 提示弹窗第二行字号（从「界面」卡移入）
        char toastFsLabel[64];
        std::snprintf(toastFsLabel, sizeof(toastFsLabel),
                      "提示弹窗第二行字号：%g px（识别文本）", rs.cfg.toast_font_size);
        ui.text("toast_fs_label").text(toastFsLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastFsSlider = components::slider(ui, "slider_toast_fs");
        toastFsSlider.value(rs.cfg.toast_font_size)
                .range(8.0f, 48.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        toastFsSlider.onChange([&live](float v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_font_size = v;
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastFsSlider.build();
    });

    // AI 识别卡：始终显示（不再以「URL 已配置」为显示前提）。
    // 旧逻辑用 engineAvailable(AI)（即 ai_api_url 非空）做门槛，会形成死循环：
    // URL 为空 → 卡片隐藏 → 没地方填 URL → AI 永远不可用。
    // 改为常显，默认空值，用户可主动配置；配好 URL 后 AI 引擎才进入识别页引擎列表。
    widgets::addCard(ui, "card_ai", "AI 识别", style, inW, [&]() {
        auto segAi = components::segmented(ui, "seg_ai_provider");
        // 5 个分段，长标签（OpenAiCompatible）在大字号下会互相重叠：
        // 用简短名 "OpenAI" 并把字号基数降到 11，保证大字号下不溢出。
        segAi.items({"OpenAI", "Doubao", "Kimi", "Zhipu", "Ollama"})
              .selected(static_cast<int>(rs.cfg.ai_provider))
              .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 11.0f)).theme(th);
        segAi.onChange([&live](int idx) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.ai_provider = static_cast<ocr_qf::AiProvider>(idx);
            ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        segAi.build();
        widgets::addInput(ui, "set_ai_url", "AI API URL", live.cfg.ai_api_url,
                          style, inW, ctx,
                          "OpenAI 兼容 vision 接口地址（如 http://127.0.0.1:11434/v1/chat/completions）。填写后 AI 引擎才会出现在识别页引擎列表。");
        widgets::addInput(ui, "set_ai_key", "AI API Key", live.cfg.ai_api_key,
                          style, inW, ctx,
                          "可选。本地服务（如 Ollama）通常留空；云端 API 填对应的密钥。");
        widgets::addInput(ui, "set_ai_model", "AI 模型名", live.cfg.ai_model,
                          style, inW, ctx,
                          "视觉模型名称（如 qwen2.5-vl、gpt-4o、glm-4v 等）。");
    });

    // 引擎路径卡：只列出「已安装引擎」的路径项。
    // 主 zip 仅自带 onnx → 只剩 2 个输入框（onnx 模型目录 + onnxruntime.dll），
    // 未下载的 tiny/paddle 路径不再显示。
    // 用局部计数判断是否至少有一个引擎可用，避免空卡片。
    const bool anyEngine = engineAvailable(rs.cfg, ocr_qf::EngineType::Tiny)
                        || engineAvailable(rs.cfg, ocr_qf::EngineType::Paddle)
                        || engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx);
    if (anyEngine) {
        widgets::addCard(ui, "card_paths", "引擎路径", style, inW, [&]() {
            if (engineAvailable(rs.cfg, ocr_qf::EngineType::Tiny)) {
                widgets::addInput(ui, "set_venv", "Python 解释器 / 轻量运行时", live.cfg.venv_python,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_tiny_worker", "tiny worker 脚本", live.cfg.tiny_worker,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_tiny_model", "tiny 模型目录", live.cfg.tiny_model_dir,
                                  style, inW, ctx);
            }
            if (engineAvailable(rs.cfg, ocr_qf::EngineType::Paddle)) {
                widgets::addInput(ui, "set_paddle_exe", "PaddleOCR-json.exe", live.cfg.paddle_exe,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_paddle_model", "PaddleOCR 模型目录", live.cfg.paddle_model_dir,
                                  style, inW, ctx);
            }
            if (engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx)) {
                widgets::addInput(ui, "set_onnx_model", "onnx 模型目录（det/rec）", live.cfg.onnx_model_dir,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_onnx_runtime", "onnxruntime.dll 路径", live.cfg.onnx_runtime,
                                  style, inW, ctx, "留空则自动探测系统路径");

                // ── 分块检测（det tiling）──
                // 大图按块分别过 det 再跨块去重，绕开 960px 缩放上限，
                // 提升整屏/大图场景的小字检出率。默认关闭（0）。
                widgets::addCheckboxWithTip(ui, "chk_det_tile", "大图分块检测（onnx）",
                    rs.cfg.det_tile_size > 0,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        // 开 → 恢复推荐默认 512；关 → 0（整图检测）
                        live.cfg.det_tile_size = on ? 512 : 0;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，宽或高超过 1200px 的图按块分别检测再合并，"
                    "小字更准但耗时增加；仅 onnx 引擎生效。",
                    style, inW, tipZ);

                // 块大小输入：int 语义，手动构造输入框（addInput 绑定的是 string&）。
                // onChange 解析后经 ocr_qf::clampTileSize 钳制（64~4096，0=关闭）
                // 再写 live.cfg；非法输入不写入。钳制规则与 loadConfig/saveConfig
                // 共用同一实现（步骤 G：validateConfig 集中化），改范围只改一处。
                // ⓘ 浮层必须包在列容器内（相对列原点定位），与 addInput 带 tip 的写法一致。
                ui.column("set_det_tile_size.wrap").width(inW).gap(8.0f)
                   .content([&] {
                    ui.text("set_det_tile_size.label")
                       .text("分块块大小（px）").fontSize(widgets::scaledFont(style.fs, 12.0f))
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(components::theme::withOpacity(th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Left).build();
                    auto tileIn = components::input(ui, "set_det_tile_size");
                    {
                        char tileBuf[16];
                        std::snprintf(tileBuf, sizeof(tileBuf), "%d", rs.cfg.det_tile_size);
                        tileIn.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
                              .value(tileBuf).placeholder("512").theme(th);
                    }
                    tileIn.onChange([&live](const std::string& v) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        try {
                            // 钳制规则集中于 clampTileSize（0=关闭；正数钳 64~4096），
                            // 与 loadConfig/saveConfig 的 validateConfig 同一实现。
                            live.cfg.det_tile_size = ocr_qf::clampTileSize(std::stoi(v));
                        } catch (...) {
                            // 非法输入：不改动配置
                        }
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    });
                    tileIn.build();
                    widgets::addInfo(ui, "set_det_tile_size",
                            "推荐 512。范围 64~4096，超范围自动钳制；0 = 关闭分块。改动后下次识别生效。",
                            16.0f, 16.0f, style, inW, tipZ);
                   })
                   .build();

                // ── 二次识别（rec refine）──
                // 低置信度块放大后重识别一次，取更可信结果替换；高置信块直通。
                // 默认关闭；仅 onnx 引擎生效（引擎层实现，其他引擎忽略）。
                widgets::addCheckboxWithTip(ui, "chk_rec_refine", "低置信度二次识别（onnx）",
                    rs.cfg.rec_refine,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_refine = on;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，置信度低于阈值的文字块会放大后重新识别一次，"
                    "更可信才替换；仅 onnx 引擎生效，耗时略增。",
                    style, inW, tipZ);

                // ── 低置信块定向增强预处理（rec.enhance，步骤 F）──
                // 二次识别的低置信块 crop 先做「灰度化 + CLAHE 对比度增强」
                // 再进 rec，提升模糊/低对比度/光照不均场景准确率。
                // 仅在「低置信度二次识别」开启时才有意义（依赖其路径）。
                widgets::addCheckboxWithTip(ui, "chk_rec_enhance", "低置信块增强预处理（onnx）",
                    rs.cfg.rec_enhance,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_enhance = on;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，二次识别的低置信块先做灰度化+CLAHE 对比度增强再识别，"
                    "模糊/低对比度文字更准；需同时开启上方二次识别。耗时略增。",
                    style, inW, tipZ);

                // 阈值输入：float 语义，手动构造（addInput 绑定 string&）。
                // onChange 解析后经 ocr_qf::clampRefineThreshold 钳制（0.1~0.99）
                // 再写 live.cfg；非法输入不写入。钳制规则与 loadConfig/saveConfig
                // 共用同一实现（步骤 G：validateConfig 集中化）。
                // ⓘ 浮层包在列容器内（相对列原点定位），与 det_tile 写法一致。
                ui.column("set_rec_threshold.wrap").width(inW).gap(8.0f)
                   .content([&] {
                    ui.text("set_rec_threshold.label")
                       .text("二次识别置信度阈值").fontSize(widgets::scaledFont(style.fs, 12.0f))
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(components::theme::withOpacity(th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Left).build();
                    auto thrIn = components::input(ui, "set_rec_threshold");
                    {
                        char thrBuf[16];
                        std::snprintf(thrBuf, sizeof(thrBuf), "%.2f", rs.cfg.rec_refine_threshold);
                        thrIn.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
                              .value(thrBuf).placeholder("0.75").theme(th);
                    }
                    thrIn.onChange([&live](const std::string& v) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        try {
                            // 钳制规则集中于 clampRefineThreshold（0.1~0.99，
                            // 越界自动收敛，避免误设 0/1 失去意义），
                            // 与 loadConfig/saveConfig 的 validateConfig 同一实现。
                            live.cfg.rec_refine_threshold =
                                ocr_qf::clampRefineThreshold(std::stod(v));
                        } catch (...) {
                            // 非法输入：不改动配置
                        }
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    });
                    thrIn.build();
                    widgets::addInfo(ui, "set_rec_threshold",
                            "置信度低于该值的块触发二次识别（放大重识别）。"
                            "范围 0.1~0.99，默认 0.75；超范围自动钳制。改动后下次识别生效。",
                            16.0f, 16.0f, style, inW, tipZ);
                   })
                   .build();

                // ── ORT 会话选项（性能调优，仅 onnx 引擎生效）──
                // 改配置需重启引擎（会话选项只在 CreateSession 时生效），
                // 与 refine 的「即时生效」不同，保存后下次启动才应用。

                // 1) 图优化等级复选框：开 = ORT_EXTENDED（高级图分割），关 = ORT_ALL
                widgets::addCheckboxWithTip(ui, "chk_ort_extended", "扩展图优化（onnx）",
                    rs.cfg.rec_graph_opt == 1,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_graph_opt = on ? 1 : 0;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后启用 ORT 图分割等高级优化，推理更快但首次编译开销略增；"
                    "仅 onnx 引擎生效，需重启引擎。",
                    style, inW, tipZ);

                // 2) intra-op 线程数输入：int 语义，手动构造（与 det_tile 同款交互）
                //    0 = 不设置（ORT 默认=物理核数）；onChange 经 ocr_qf::clampIntraThreads
                //    钳制（1~256），非法输入不写入。钳制规则与 loadConfig/saveConfig
                //    共用同一实现（步骤 G：validateConfig 集中化）。
                ui.column("set_intra_threads.wrap").width(inW).gap(8.0f)
                   .content([&] {
                    ui.text("set_intra_threads.label")
                       .text("推理线程数（0=自动）").fontSize(widgets::scaledFont(style.fs, 12.0f))
                       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                       .color(components::theme::withOpacity(th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Left).build();
                    auto thrIn2 = components::input(ui, "set_intra_threads");
                    {
                        char thrBuf[16];
                        std::snprintf(thrBuf, sizeof(thrBuf), "%d", rs.cfg.rec_intra_threads);
                        thrIn2.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
                              .value(thrBuf).placeholder("0").theme(th);
                    }
                    thrIn2.onChange([&live](const std::string& v) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        try {
                            // 钳制规则集中于 clampIntraThreads（0=自动；
                            // 正数钳 1~256 防止超量线程争抢），
                            // 与 loadConfig/saveConfig 的 validateConfig 同一实现。
                            live.cfg.rec_intra_threads =
                                ocr_qf::clampIntraThreads(std::stoi(v));
                        } catch (...) {
                            // 非法输入：不改动配置
                        }
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    });
                    thrIn2.build();
                    widgets::addInfo(ui, "set_intra_threads",
                            "ORT 单次推理的并行线程数。0 = 自动（物理核数）；"
                            "物理核多时可设 4~8 避免超线程争抢。范围 1~256，"
                            "需重启引擎生效（会话选项只在启动时应用）。",
                            16.0f, 16.0f, style, inW, tipZ);
                   })
                   .build();
            }
        });
    }

    widgets::addCard(ui, "card_translate", "翻译参数", style, inW, [&]() {
        // 「识别后自动复制」已移至「识别后行为」卡（与复制成功提示弹窗同属
        // 识别完成后的联动行为，归类更清晰）；本卡只保留翻译相关选项。
        widgets::addCheckboxWithTip(ui, "chk_translate", "执行翻译", rs.cfg.enable_translate,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.enable_translate = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "关闭后只输出识别结果，不进行翻译。",
            style, inW, tipZ);
        // 翻译参数卡：只列出「当前翻译后端」相关字段，减少无关输入。
        // 四个后端各自只暴露自己的必填项，避免一次性铺开 6 个字段。
        switch (rs.cfg.translate_backend) {
            case ocr_qf::TranslateBackend::MyMemory:
                widgets::addInput(ui, "set_myemail", "MyMemory 邮箱（可选）", live.cfg.mymemory_email,
                                  style, inW, ctx);
                break;
            case ocr_qf::TranslateBackend::OnlineApi:
                widgets::addInput(ui, "set_online_url", "在线 API URL", live.cfg.online_api_url,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_online_key", "在线 API Key", live.cfg.online_api_key,
                                  style, inW, ctx);
                break;
            case ocr_qf::TranslateBackend::LocalHttp:
                widgets::addInput(ui, "set_local_url", "本地 HTTP URL", live.cfg.local_http_url,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_local_model", "本地 HTTP 模型名", live.cfg.local_http_model,
                                  style, inW, ctx);
                break;
            case ocr_qf::TranslateBackend::LlamaCpp:
                widgets::addInput(ui, "set_llama_exe", "llama.cpp 可执行文件", live.cfg.llamacpp_exe,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_llama_model", "llama.cpp GGUF 模型", live.cfg.llamacpp_model,
                                  style, inW, ctx);
                break;
        }
    });

    // ── 卡片：应用（重启）──
    // 「重启」用于让需要重启后生效的设置重新加载（如 rec.intra_threads /
    // rec.graph_opt / det.tile_size 等会话级选项，只在引擎 CreateSession 时读取）。
    // 重启流程：保存配置 → 关引擎 → 释放单实例互斥体 → 启新进程 → 退本进程
    // （见 ui_flow.cpp restartApp）。与托盘菜单「重启」同一入口。
    widgets::addCard(ui, "card_app", "应用", style, inW, [&]() {
        widgets::hint(ui, "hint_restart",
                      "部分设置（如推理线程数、图优化等级、分块块大小）需重启后生效。"
                      "点击「重启」将保存当前配置并重新启动应用。",
                      style);
        auto btnRestart = components::button(ui, "btn_restart");
        btnRestart.icon(0xF021).text("重启")          // 0xF021 = refresh/重启图标
               .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true);
        btnRestart.onClick([&live]() {
            // restartApp 内部完成保存配置/关引擎/释放互斥体/启新进程/shutdown，
            // 调用后本进程即将退出，无需再 requestUpdate。
            restartApp(live);
        });
        btnRestart.build();
    });
}

} // namespace app