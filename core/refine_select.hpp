// core/refine_select.hpp
// 二次识别（rec refine）候选选择纯逻辑。
//
// 背景：onnx 引擎首次识别后逐块得到行级置信度（CTC 选中字符最大概率均值），
// 低置信度块往往是缩略图模糊/字距过密导致识别错误。对这类块用放大后的
// crop 再识别一次，取「更可信」的结果替换原块，可提升文字准确率。
//
// 本头文件只做「选哪些块、放大多少」的纯计算，不依赖 OpenCV/ORT，
// 可单独单元测试。
#pragma once
#include "types.hpp"

#include <algorithm>
#include <vector>

namespace ocr_qf {

// 二次识别参数（与 rec.refine_* / rec.enhance 配置一一对应）
struct RefineParams {
    bool enabled = false;      // 总开关（rec.refine）
    double threshold = 0.75;   // 置信度阈值（rec.refine_threshold）
    double scale = 2.0;        // 放大倍数
    // 低置信块定向增强预处理（rec.enhance）：二次识别的 crop 先做
    // 「灰度化 + CLAHE 对比度增强」再进 rec。
    // 注意：筛选逻辑不受该开关影响（enhance 与否都选中同一批低置信块），
    // 实际增强由引擎侧（ort_engine.cpp enhanceCrop）执行，本头文件仅透传。
    bool enhance = false;
};

// 放大前 crop 的最小边长（px）。
// 低于该值说明文字本就极小，再放大只会引入插值噪声，识别反而更差，跳过。
constexpr int kRefineMinCropSide = 20;

// 选择需要二次识别的块下标：
//  - enabled=false → 返回空（零开销，不触发任何二次识别）
//  - 块 confidence < threshold
//  - crop 两维（w/h，来自 OcrBlock 外接矩形）都 >= kRefineMinCropSide
// 返回下标升序（保持阅读顺序，便于日志与调试）。
inline std::vector<size_t> selectRefineBlocks(const OcrResult& res,
                                              const RefineParams& p) {
    std::vector<size_t> out;
    if (!p.enabled || res.blocks.empty()) return out;
    for (size_t i = 0; i < res.blocks.size(); ++i) {
        const OcrBlock& b = res.blocks[i];
        if (b.confidence >= p.threshold) continue;            // 高置信块直通
        if (b.w < kRefineMinCropSide || b.h < kRefineMinCropSide) continue; // 太小不放大
        out.push_back(i);
    }
    return out;
}

// 二次识别结果合并（原地修改 res.blocks）：
// 对每个候选块，仅当二次结果「更可信」才替换文本与置信度；
// 几何（x/y/w/h）始终保留首次识别值——二次放大 crop 的坐标映射存在
// 亚像素误差，不应反向改变块位置。
// 返回实际发生替换的块数。
// 该函数不做阈值判断（调用方已用 selectRefineBlocks 筛好），
// 但二次结果置信度若低于原值也拒绝替换（双保险，防低质量二次结果覆盖）。
inline int applyRefineBlocks(OcrResult& res, const std::vector<size_t>& idx,
                             const std::vector<std::string>& texts,
                             const std::vector<double>& confs) {
    int replaced = 0;
    for (size_t k = 0; k < idx.size(); ++k) {
        if (idx[k] >= res.blocks.size()) continue;
        OcrBlock& b = res.blocks[idx[k]];
        // 双保险：二次结果必须更可信才替换（空文本或低置信不覆盖原结果）
        if (k < texts.size() && k < confs.size() && confs[k] > b.confidence) {
            b.text = texts[k];
            b.confidence = confs[k];
            ++replaced;
        }
    }
    return replaced;
}

} // namespace ocr_qf