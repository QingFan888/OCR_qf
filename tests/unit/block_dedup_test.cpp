// tests/unit/block_dedup_test.cpp
// 分块检测后「文本级重复框」去重的单元测试：normalizeBlockText /
// blocksGeomNear / dedupByText。不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "core/block_dedup.hpp"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// 构造一个测试块（文本 + 置信度 + 几何）
static OcrBlock mkBlock(const std::string& text, double conf,
                        int x, int y, int w, int h) {
    OcrBlock b;
    b.text = text;
    b.confidence = conf;
    b.x = x; b.y = y; b.w = w; b.h = h;
    return b;
}

// 判断下标集合是否包含某下标
static bool has(const std::vector<size_t>& v, size_t k) {
    for (size_t i : v) if (i == k) return true;
    return false;
}

int main() {
    // ── 用例 1：normalizeBlockText 空白归一化 ──
    {
        check(normalizeBlockText("Hello World") == "Hello World",
              "case1: plain text unchanged");
        check(normalizeBlockText("  Hello  World  ") == "Hello World",
              "case1b: trim and collapse spaces");
        check(normalizeBlockText("a\tb\nc") == "a b c",
              "case1c: tab/newline collapsed to space");
        check(normalizeBlockText("") == "", "case1d: empty stays empty");
        check(normalizeBlockText("   ") == "", "case1e: spaces only -> empty");
    }

    // ── 用例 2：blocksGeomNear 同框中心 → true ──
    {
        OcrBlock a = mkBlock("t", 0.9, 100, 100, 200, 40);
        OcrBlock b = mkBlock("t", 0.8, 102, 101, 200, 40);
        check(blocksGeomNear(a, b), "case2: near-identical boxes geom-near");
    }

    // ── 用例 3：blocksGeomNear 相距很远 → false ──
    {
        OcrBlock a = mkBlock("t", 0.9, 0, 0, 100, 40);
        OcrBlock b = mkBlock("t", 0.8, 500, 300, 100, 40);
        check(!blocksGeomNear(a, b), "case3: far-apart boxes not geom-near");
    }

    // ── 用例 4：blocksGeomNear 中心距离临界（ref=max(w,h)=200, 阈值 0.8*200=160）──
    {
        // 中心点 (100,20) 与 (260,20)：距离 160 = 阈值边界 → 不近似（>= 即 false）
        OcrBlock a = mkBlock("t", 0.9, 0, 0, 200, 40);    // center (100,20)
        OcrBlock b = mkBlock("t", 0.8, 160, 0, 200, 40);  // center (260,20)
        check(!blocksGeomNear(a, b), "case4: dist == threshold -> not near");
        // 中心点 (100,20) 与 (250,20)：距离 150 < 160 → 近似
        OcrBlock c = mkBlock("t", 0.8, 150, 0, 200, 40);  // center (250,20)
        check(blocksGeomNear(a, c), "case4b: dist < threshold -> near");
    }

    // ── 用例 5：空框不参与比较 ──
    {
        OcrBlock a = mkBlock("t", 0.9, 0, 0, 0, 40);
        OcrBlock b = mkBlock("t", 0.8, 100, 100, 200, 40);
        check(!blocksGeomNear(a, b), "case5: zero-width box never geom-near");
    }

    // ── 用例 6：dedupByText 分块边界切开同一行 → 合并 ──
    // 模拟：一行 "Hello World" 被切为 "Hello" 与 "World"（中心距离近），
    // 文本不同 → 不合并（这是正常切分，不应误并）。
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.9, 0, 0, 100, 40));
        blocks.push_back(mkBlock("World", 0.9, 110, 0, 100, 40));
        auto kept = dedupByText(blocks);
        check(kept.size() == 2, "case6: different text not merged");
    }

    // ── 用例 7：dedupByText 相同文本 + 几何近似 → 合并（保留高置信）──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.6, 0, 0, 200, 40));   // 低置信
        blocks.push_back(mkBlock("Hello", 0.9, 10, 5, 200, 40));  // 高置信
        auto kept = dedupByText(blocks);
        check(kept.size() == 1, "case7: same-text near-geom merged -> 1 kept");
        check(kept[0] == 1, "case7b: kept higher-confidence one");
    }

    // ── 用例 8：dedupByText 相同文本但几何远离 → 不合并 ──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Total", 0.9, 0, 0, 100, 40));       // 页眉
        blocks.push_back(mkBlock("Total", 0.8, 800, 600, 100, 40));   // 页脚同名
        auto kept = dedupByText(blocks);
        check(kept.size() == 2, "case8: same-text far-apart not merged");
    }

    // ── 用例 9：dedupByText 文本不同 → 不合并（即使几何近似、置信度相同）──
    // 语义说明：重复判定是「文本完全相同」，"Hello" 与 "Hello World"
    // 是不同的文本，不属于重复框，不应合并。
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.9, 0, 0, 200, 40));
        blocks.push_back(mkBlock("Hello World", 0.9, 10, 0, 300, 40));
        auto kept = dedupByText(blocks);
        check(kept.size() == 2, "case9: different text not merged even if near");
    }

    // ── 用例 10：dedupByText 空白差异不影响判定 ──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello  World", 0.9, 0, 0, 200, 40));   // 双空格
        blocks.push_back(mkBlock("Hello World", 0.8, 10, 5, 200, 40));   // 单空格
        auto kept = dedupByText(blocks);
        check(kept.size() == 1, "case10: whitespace diff normalized -> merged");
        check(kept[0] == 0, "case10b: kept higher-confidence one");
    }

    // ── 用例 11：dedupByText 空文本不参与去重 ──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("", 0.1, 0, 0, 50, 20));
        blocks.push_back(mkBlock("", 0.2, 10, 5, 50, 20));
        auto kept = dedupByText(blocks);
        check(kept.size() == 2, "case11: empty-text blocks kept");
    }

    // ── 用例 12：dedupByText 输入为空 → 空输出 ──
    {
        std::vector<OcrBlock> blocks;
        check(dedupByText(blocks).empty(), "case12: empty input -> empty");
    }

    // ── 用例 13：三块混合（一对重复 + 一个独立）──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.6, 0, 0, 200, 40));    // 重复-低
        blocks.push_back(mkBlock("Hello", 0.9, 10, 5, 200, 40));   // 重复-高
        blocks.push_back(mkBlock("World", 0.7, 400, 100, 150, 40)); // 独立
        auto kept = dedupByText(blocks);
        check(kept.size() == 2, "case13: mixed -> 2 kept");
        check(has(kept, 1) && has(kept, 2), "case13b: kept higher-conf + unrelated");
        check(!has(kept, 0), "case13c: dropped the lower-conf dup");
    }

    // ── 用例 14：返回下标按原顺序升序 ──
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("A", 0.9, 0, 0, 100, 40));
        blocks.push_back(mkBlock("B", 0.9, 200, 0, 100, 40));
        blocks.push_back(mkBlock("C", 0.9, 400, 0, 100, 40));
        auto kept = dedupByText(blocks);
        check(kept.size() == 3, "case14: all distinct kept");
        bool sorted = true;
        for (size_t i = 1; i < kept.size(); ++i)
            if (kept[i] <= kept[i - 1]) sorted = false;
        check(sorted, "case14b: kept indices ascending");
    }

    // ── 用例 15：同置信同长度 → 保留先出现者（下标 0）──
    // 几何：中心 (100,20) 与 (200,20)，距离 100 < 200*0.8=160 → 近似
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.9, 0, 0, 200, 40));     // 中心 (100,20)
        blocks.push_back(mkBlock("Hello", 0.9, 100, 0, 200, 40));   // 中心 (200,20)
        auto kept = dedupByText(blocks);
        check(kept.size() == 1, "case15: same-conf same-len -> keep first");
        check(kept[0] == 0, "case15b: kept index 0");
    }

    // ── 用例 16：替换语义（后出现者更优 → kept 记录其下标）──
    // 几何：中心 (100,20) 与 (200,20)，距离 100 < 160 → 近似
    {
        std::vector<OcrBlock> blocks;
        blocks.push_back(mkBlock("Hello", 0.5, 0, 0, 200, 40));      // 低置信先出现
        blocks.push_back(mkBlock("Hello", 0.9, 100, 0, 200, 40));    // 高置信后出现
        auto kept = dedupByText(blocks);
        check(kept.size() == 1, "case16: later better -> 1 kept");
        check(kept[0] == 1, "case16b: kept the better later block");
    }

    std::printf("\n%s (%d failure%s)\n", g_fail == 0 ? "ALL PASS" : "FAILURES",
                g_fail, g_fail == 1 ? "" : "s");
    return g_fail == 0 ? 0 : 1;
}