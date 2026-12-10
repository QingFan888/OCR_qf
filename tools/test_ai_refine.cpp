// AI 复核管线 CLI 复现：复刻 ui_flow_work.cpp 216~298 行的逻辑，
// 用于无人值守实测「onnx 识别 → 低置信块筛选 → 裁块 → AI 复核 → 替换」。
// 用法：test_ai_refine.exe <图片路径> [阈值，默认读 config.ini 的 ai.refine_threshold]
// 编译：见 build 步骤（需链接 onnx 引擎以复用 AIEngine 与配置加载）。
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>
#include <opencv2/opencv.hpp>

#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "engines/onnx/ort_engine.hpp"
#include "engines/ai/ai_engine.hpp"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: test_ai_refine.exe <image> [threshold]\n");
        return 2;
    }
    const std::string imgPath = argv[1];

    // 1. 加载配置（exe 同目录的 config.ini，含 ai.* 三件套）
    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig("config.ini", cfg)) {
        std::printf("loadConfig failed\n");
        return 1;
    }
    // 强制打开复核开关（测试用，不改动 config.ini）
    cfg.ai_refine_enabled = true;
    double threshold = cfg.ai_refine_threshold;
    if (argc > 2) threshold = std::stod(argv[2]);
    std::printf("config: url=%s model=%s threshold=%.2f maxBlocks=%d\n",
                cfg.ai_api_url.c_str(), cfg.ai_model.c_str(), threshold,
                cfg.ai_refine_max_blocks);

    // 2. 读图
    cv::Mat img = cv::imread(imgPath, cv::IMREAD_COLOR);
    if (img.empty()) { std::printf("imread failed: %s\n", imgPath.c_str()); return 1; }
    std::vector<unsigned char> png;
    cv::imencode(".png", img, png);

    // 3. onnx 主识别
    ocr_qf::OnnxEngine onnx;
    if (!onnx.start(cfg)) { std::printf("onnx start failed\n"); return 1; }
    ocr_qf::OcrResult r = onnx.recognize(png);
    onnx.stop();
    if (!r.ok) { std::printf("onnx recognize failed: %s\n", r.error.c_str()); return 1; }

    std::printf("\n--- onnx 原始结果（%zu 块）---\n", r.blocks.size());
    for (size_t i = 0; i < r.blocks.size(); ++i) {
        std::printf("[%zu] conf=%.4f  text=\"%s\"\n", i, r.blocks[i].confidence,
                    r.blocks[i].text.c_str());
    }

    // 4. 筛选低置信块（复刻编排层逻辑）
    std::vector<size_t> cand;
    for (size_t i = 0; i < r.blocks.size(); ++i) {
        if (r.blocks[i].confidence < threshold && !r.blocks[i].reviewedByAI)
            cand.push_back(i);
    }
    if (cand.size() > static_cast<size_t>(cfg.ai_refine_max_blocks)) {
        std::sort(cand.begin(), cand.end(), [&](size_t a, size_t b) {
            return r.blocks[a].confidence < r.blocks[b].confidence;
        });
        cand.resize(static_cast<size_t>(cfg.ai_refine_max_blocks));
        std::sort(cand.begin(), cand.end());
    }
    std::printf("\n--- 低置信候选（阈值 %.2f）：%zu 块 ---\n", threshold, cand.size());
    for (size_t i : cand)
        std::printf("  [%zu] conf=%.4f  text=\"%s\"\n", i, r.blocks[i].confidence,
                    r.blocks[i].text.c_str());
    if (cand.empty()) {
        std::printf("无低置信块，AI 复核不会触发。这就是 GUI 里的真实行为。\n");
        return 0;
    }

    // 5. 裁块 + AI 复核（复刻编排层逻辑）
    std::vector<std::vector<unsigned char>> crops;
    std::vector<size_t> validIdx;
    const int pad = 4;
    for (size_t i : cand) {
        const ocr_qf::OcrBlock& b = r.blocks[i];
        int x0 = std::max(0, b.x - pad);
        int y0 = std::max(0, b.y - pad);
        int x1 = std::min(img.cols, b.x + b.w + pad);
        int y1 = std::min(img.rows, b.y + b.h + pad);
        if (x1 <= x0 || y1 <= y0) continue;
        cv::Mat crop = img(cv::Rect(x0, y0, x1 - x0, y1 - y0));
        std::vector<unsigned char> buf;
        if (cv::imencode(".png", crop, buf)) {
            crops.push_back(std::move(buf));
            validIdx.push_back(i);
        }
    }
    std::printf("\n--- 裁块完成：%zu 块，送 AI 复核 ---\n", crops.size());

    ocr_qf::AIEngine ai;
    ai.start(cfg);
    std::vector<std::string> texts;
    std::string aiErr;
    const bool aiOk = ai.recognizeRegions(crops, texts, aiErr);
    ai.stop();
    if (!aiOk) {
        std::printf("AI 复核失败: %s\n", aiErr.c_str());
        return 1;
    }

    // 6. 替换并输出对比
    std::printf("\n--- AI 复核结果对比 ---\n");
    int replaced = 0;
    for (size_t k = 0; k < validIdx.size(); ++k) {
        ocr_qf::OcrBlock& b = r.blocks[validIdx[k]];
        const std::string before = b.text;
        if (k < texts.size() && !texts[k].empty()) {
            b.text = texts[k];
            b.confidence = 0.0;
            b.reviewedByAI = true;
            ++replaced;
            std::printf("[%zu] BEFORE: \"%s\"\n      AFTER : \"%s\"  (replaced)\n",
                        validIdx[k], before.c_str(), b.text.c_str());
        } else {
            std::printf("[%zu] BEFORE: \"%s\"\n      AFTER : (AI 无输出，保留原值)\n",
                        validIdx[k], before.c_str());
        }
    }
    std::printf("\nreplaced=%d/%zu\n", replaced, validIdx.size());

    // 7. 输出最终全文（模拟 GUI 上屏内容）
    auto segmented = r.buildSegmented();
    std::printf("\n--- 最终上屏全文 ---\n%s\n", r.fullTextOf(segmented).c_str());
    return 0;
}