// tests/unit/refine_select_test.cpp
// 二次识别（rec refine）候选选择与合并的纯逻辑单元测试：
// selectRefineBlocks / applyRefineBlocks（core/refine_select.hpp）。
// 不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "core/refine_select.hpp"
#include <cstdio>
#include <string>
#include <vector>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// 构造一个测试块（几何固定，仅文本与置信度变化）。
// 默认 w/h 必须 >= kRefineMinCropSide(20)，否则会被尺寸规则跳过；
// 尺寸相关的用例在各自内部显式传小值。
static OcrBlock mkBlock(const std::string& text, double conf, int w = 40, int h = 24) {
    OcrBlock b;
    b.text = text;
    b.confidence = conf;
    b.x = 0; b.y = 0; b.w = w; b.h = h;
    return b;
}

int main() {
    RefineParams p;
    p.enabled = true;
    p.threshold = 0.75;
    p.scale = 2.0;

    // ── 用例 1：开关关闭 → 零候选（不触发任何二次识别）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("abc", 0.30));   // 低置信但开关关闭
        p.enabled = false;
        auto sel2 = selectRefineBlocks(r, p);
        check(sel2.empty(), "case1: disabled -> no candidates");
        // 恢复默认开关状态，供后续用例使用
        p.enabled = true;
    }

    // ── 用例 2：低置信块被选中，高置信块直通 ──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("hi", 0.95));    // 高置信：直通
        r.blocks.push_back(mkBlock("lo", 0.40));    // 低置信：选中
        r.blocks.push_back(mkBlock("mid", 0.75));   // 等于阈值：不算低（>= 跳过）
        r.blocks.push_back(mkBlock("lo2", 0.60));   // 低置信：选中
        auto sel = selectRefineBlocks(r, p);
        check(sel.size() == 2, "case2: two low-conf blocks selected");
        check(sel.size() == 2 && sel[0] == 1 && sel[1] == 3,
              "case2b: selected indices are 1 and 3 (order preserved)");
    }

    // ── 用例 3：阈值边界（低于才选中，等于/高于不选）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("a", 0.74));     // < 0.75：选中
        r.blocks.push_back(mkBlock("b", 0.75));     // == 0.75：不选
        r.blocks.push_back(mkBlock("c", 0.76));     // > 0.75：不选
        auto sel = selectRefineBlocks(r, p);
        check(sel.size() == 1 && sel[0] == 0, "case3: only confidence < threshold selected");
    }

    // ── 用例 4：crop 过小的块跳过（放大只会引入插值噪声）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("tiny", 0.30, 10, 10));   // w<20：跳过
        r.blocks.push_back(mkBlock("short", 0.30, 40, 8));   // h<20：跳过
        r.blocks.push_back(mkBlock("ok", 0.30, 40, 20));     // 恰好 20：选中
        auto sel = selectRefineBlocks(r, p);
        check(sel.size() == 1 && sel[0] == 2, "case4: blocks with side < 20 skipped");
    }

    // ── 用例 5：空结果 → 无候选 ──
    {
        OcrResult r;
        auto sel = selectRefineBlocks(r, p);
        check(sel.empty(), "case5: empty result -> no candidates");
    }

    // ── 用例 6：applyRefineBlocks 更可信才替换（文本+置信度）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("old1", 0.40));
        r.blocks.push_back(mkBlock("old2", 0.50));
        r.blocks.push_back(mkBlock("old3", 0.30));
        std::vector<size_t> idx{0, 1, 2};
        std::vector<std::string> texts{"new1", "new2", "new3"};
        std::vector<double> confs{0.90, 0.20, 0.31};   // 0 和 2 更可信；1 更差
        int replaced = applyRefineBlocks(r, idx, texts, confs);
        check(replaced == 2, "case6: only more-confident blocks replaced (2 of 3)");
        check(r.blocks[0].text == "new1" && std::fabs(r.blocks[0].confidence - 0.90) < 1e-9,
              "case6b: block 0 replaced with better result");
        check(r.blocks[1].text == "old2" && std::fabs(r.blocks[1].confidence - 0.50) < 1e-9,
              "case6c: block 1 kept original (worse second pass)");
        check(r.blocks[2].text == "new3" && std::fabs(r.blocks[2].confidence - 0.31) < 1e-9,
              "case6d: block 2 replaced (slightly better)");
    }

    // ── 用例 7：几何保留首次值（放大 crop 不反向改块位置）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("old", 0.40, 40, 24));
        r.blocks[0].x = 100; r.blocks[0].y = 200;
        std::vector<size_t> idx{0};
        std::vector<std::string> texts{"new"};
        std::vector<double> confs{0.90};
        applyRefineBlocks(r, idx, texts, confs);
        check(r.blocks[0].x == 100 && r.blocks[0].y == 200 &&
              r.blocks[0].w == 40 && r.blocks[0].h == 24,
              "case7: geometry preserved from first pass");
    }

    // ── 用例 8：结果数组长度不足 → 该块不替换（防越界）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("old", 0.40));
        std::vector<size_t> idx{0};
        std::vector<std::string> texts;             // 空：无结果
        std::vector<double> confs;
        int replaced = applyRefineBlocks(r, idx, texts, confs);
        check(replaced == 0, "case8: missing second-pass result -> no replace");
        check(r.blocks[0].text == "old", "case8b: original text intact");
    }

    // ── 用例 9：越界下标跳过（idx 超出 blocks 范围）──
    {
        OcrResult r;
        r.blocks.push_back(mkBlock("old", 0.40));
        std::vector<size_t> idx{5};                 // 越界
        std::vector<std::string> texts{"new"};
        std::vector<double> confs{0.90};
        int replaced = applyRefineBlocks(r, idx, texts, confs);
        check(replaced == 0, "case9: out-of-range index skipped");
    }

    // ── 用例 10：阈值自定义（0.5）→ 选中范围变化 ──
    {
        RefineParams p2;
        p2.enabled = true;
        p2.threshold = 0.5;
        OcrResult r;
        r.blocks.push_back(mkBlock("a", 0.60));     // > 0.5：不选
        r.blocks.push_back(mkBlock("b", 0.40));     // < 0.5：选中
        auto sel = selectRefineBlocks(r, p2);
        check(sel.size() == 1 && sel[0] == 1, "case10: custom threshold 0.5 selects only 0.40");
    }

    std::printf("\n%s (%d failures)\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}