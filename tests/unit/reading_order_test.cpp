// 阅读顺序测试（纯逻辑，无需引擎/截图）：
//   用例 1：乱序检测框 → sortInReadingOrder → 期望按「行聚类 → 行内 x」重排。
//   用例 2：同段相邻两行（中线距 <= 0.75*行高 且水平重叠）→ fullText → 期望直拼。
//   用例 3：段落间距大 → fullText → 期望换行。
//   用例 4：同行相邻块 → 中文小间距直拼；西文（含字母数字）补空格。
//   用例 5：排序幂等性。
// 判定：全部断言通过返回 0，否则返回 1。
#include "core/types.hpp"

#include <cstdio>
#include <string>

using ocr_qf::OcrBlock;
using ocr_qf::OcrResult;

static int g_fail = 0;

static void check(bool cond, const char* what) {
    printf("[%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_fail;
}

// 便捷构造块
static OcrBlock blk(const std::string& t, int x, int y, int w, int h) {
    OcrBlock b;
    b.text = t;
    b.x = x; b.y = y; b.w = w; b.h = h;
    return b;
}

int main() {
    printf("=== reading-order / fullText test ===\n");

    // ── 用例 1：乱序块重排 ──
    // 期望阅读顺序：第 1 行「AAA BBB」，第 2 行「CCC DDD」
    {
        OcrResult r;
        r.blocks.push_back(blk("CCC", 10, 60, 80, 20));   // 行2 左
        r.blocks.push_back(blk("AAA", 10, 10, 80, 20));   // 行1 左
        r.blocks.push_back(blk("DDD", 200, 60, 80, 20));  // 行2 右
        r.blocks.push_back(blk("BBB", 200, 10, 80, 20));  // 行1 右
        r.sortInReadingOrder();
        std::string order;
        for (const auto& b : r.blocks) order += b.text + " ";
        check(order == "AAA BBB CCC DDD ", "用例1: 乱序块重排为阅读顺序");
    }

    // ── 用例 2：同段相邻两行直拼 ──
    // 行高 40，中线 20/45，差 25 <= 2.0*40=80 且垂直投影重叠 → 直拼
    {
        OcrResult r;
        r.blocks.push_back(blk("第一段上半", 0, 0, 200, 40));
        r.blocks.push_back(blk("第一段下半", 0, 25, 200, 40));
        check(r.fullText() == "第一段上半第一段下半", "用例2: 同段两行直拼");
    }

    // ── 用例 3：不同段落换行（中线距超过 2 倍行高）──
    // 行高 20，中线距 100 > 2.0*20=40 → 换行
    {
        OcrResult r;
        r.blocks.push_back(blk("段落一", 0, 0, 200, 20));
        r.blocks.push_back(blk("段落二", 0, 100, 200, 20));
        std::string s = r.fullText();
        // 期望串用显式 UTF-8 字节，避免源文件编码/执行字符集差异
        static const unsigned char wantBytes[] = {
            0xE6, 0xAE, 0xB5, 0xE8, 0x90, 0xBD, 0xE4, 0xB8, 0x80, // 段落一
            0x0A,                                                    // \n
            0xE6, 0xAE, 0xB5, 0xE8, 0x90, 0xBD, 0xE4, 0xBA, 0x8C   // 段落二
        };
        std::string want((const char*)wantBytes, sizeof(wantBytes));
        check(s == want, "用例3: 不同段落换行");
    }

    // ── 用例 4a：中文同行小间距直拼 ──
    // 中线距 0 → 同一行；gap=5 <= 0.35*20=7 → 直拼（纯中文不补空格）
    {
        OcrResult r;
        r.blocks.push_back(blk("你好", 0, 0, 40, 20));
        r.blocks.push_back(blk("世界", 45, 0, 40, 20));
        check(r.fullText() == "你好世界", "用例4a: 中文同行小间距直拼");
    }

    // ── 用例 4b：西文同行补空格 ──
    // gap=4 <= 7 且含字母数字 → 补空格
    {
        OcrResult r;
        r.blocks.push_back(blk("Hello", 0, 0, 50, 20));
        r.blocks.push_back(blk("World", 54, 0, 50, 20));
        check(r.fullText() == "Hello World", "用例4b: 西文同行补空格");
    }

    // ── 用例 5：排序幂等 ──
    {
        OcrResult r;
        r.blocks.push_back(blk("X", 300, 50, 50, 20));
        r.blocks.push_back(blk("Y", 0, 50, 50, 20));
        r.sortInReadingOrder();
        std::string first = r.blocks[0].text;
        r.sortInReadingOrder();
        check(r.blocks[0].text == first && first == "Y", "用例5: 排序幂等");
    }

    // ── 用例 6：buildSegmented 与 fullText 一致性 + 块索引映射 ──
    // 三块：行1「AAA」「BBB」（同行小间距直拼），行2「CCC」（换行）。
    // 期望分段：["AAA"," BBB","\nCCC"]，块索引 [0,1,2]，
    // 且 fullTextOf(segs) == fullText()。
    {
        OcrResult r;
        r.blocks.push_back(blk("AAA", 0, 0, 80, 20));
        r.blocks.push_back(blk("BBB", 85, 0, 80, 20));
        r.blocks.push_back(blk("CCC", 0, 100, 80, 20));
        auto seg = r.buildSegmented();
        check(seg.segs.size() == 3, "用例6a: 分段数量=3");
        bool ok = seg.segs.size() == 3 &&
                  seg.segs[0].text == "AAA" && seg.segs[0].blockIndex == 0 &&
                  seg.segs[1].text == " BBB" && seg.segs[1].blockIndex == 1 &&
                  seg.segs[2].text == "\nCCC" && seg.segs[2].blockIndex == 2;
        check(ok, "用例6b: 分段文本与前缀正确");
        check(r.fullTextOf(seg) == r.fullText(), "用例6c: fullTextOf(segs)==fullText()");
    }

    // ── 用例 7a：同段续行仍成立（prev 段无前缀换行 → 允许直拼）──
    // 块1「AAA」[0,20) 无换行前缀；块2 [15,35) 与块1 垂直重叠（交集 [15,20)），
    // 中线 25 vs 10 差 15 > 0.5*20=10（非同行）且 <= 2*20=40 → 续行分支，
    // prev 段无换行前缀 → 直拼。
    {
        OcrResult r;
        r.blocks.push_back(blk("AAA", 0, 0, 80, 20));
        r.blocks.push_back(blk("BBB", 0, 15, 80, 20));
        check(r.fullText() == "AAABBB", "用例7a: 同段续行直拼仍成立");
    }

    // ── 用例 7b：分块切行不粘连（prev 段以换行开头 → 禁止续行直拼）──
    // 模拟分块检测把一行切成两段：块1 是行1 起点（无前缀），块2 是行2 起点
    // （前缀 "\n"）。块3 与块2 垂直重叠（[110,130) ∩ [100,120) = [110,120)）、
    // 中线距 15 <= 2*20=40，几何上完全像块2 的续行；但块2 段以换行开头
    // （是行2 的起点）→ 续行保护生效，块3 必须换行，不能直拼成 "BBBCCC"。
    {
        OcrResult r;
        r.blocks.push_back(blk("AAA", 0, 0, 80, 20));      // 行1
        r.blocks.push_back(blk("BBB", 0, 100, 80, 20));    // 行2（与前块换行）
        r.blocks.push_back(blk("CCC", 0, 115, 80, 20));    // 与块2 重叠且非同行，几何像续行
        auto seg = r.buildSegmented();
        check(seg.segs.size() == 3, "用例7b1: 分段数量=3");
        bool ok = seg.segs.size() == 3 &&
                  seg.segs[1].text == "\nBBB" &&
                  seg.segs[2].text == "\nCCC";   // 关键：CCC 前是换行而非直拼
        check(ok, "用例7b: 分块切行不粘连（CCC 换行）");
        check(r.fullText() == "AAA\nBBB\nCCC", "用例7b2: fullText 逐行换行");
    }

    // ── 用例 8：跨块行合并（分块检测把一行切成两半 → 合并回完整行）──
    // 模拟分块：行1 被切成左块「Hello World」[0,300) 与右块「Foo」[280,360)，
    // 两块中线接近且水平投影有交集（[280,300)）→ sortInReadingOrder 应合并为
    // 单块「Hello World Foo」（西文补空格），fullText 只产生一次换行。
    {
        OcrResult r;
        r.blocks.push_back(blk("Foo", 280, 0, 80, 20));     // 右半（x 大）
        r.blocks.push_back(blk("Hello World", 0, 0, 300, 20)); // 左半
        r.sortInReadingOrder();
        check(r.blocks.size() == 1, "用例8a: 两半合并为单块");
        check(!r.blocks.empty() && r.blocks[0].text == "Hello World Foo",
              "用例8b: 合并文本正确（西文补空格）");
        check(r.fullText() == "Hello World Foo", "用例8c: fullText 单行");
    }

    // ── 用例 8d：中文分块两半直拼（不补空格）──
    {
        OcrResult r;
        r.blocks.push_back(blk("世界", 90, 0, 40, 20));    // 右半，与左半重叠 [90,100)
        r.blocks.push_back(blk("你好", 0, 0, 100, 20));    // 左半
        r.sortInReadingOrder();
        check(r.blocks.size() == 1, "用例8d1: 中文两半合并为单块");
        check(!r.blocks.empty() && r.blocks[0].text == "你好世界",
              "用例8d2: 中文直拼不补空格");
    }

    // ── 用例 8e：完全分离的两块不合并 ──
    // 两块中线相同但 x 区间相距很远（无交集）→ 不合并，保持两块。
    {
        OcrResult r;
        r.blocks.push_back(blk("X", 300, 50, 50, 20));
        r.blocks.push_back(blk("Y", 0, 50, 50, 20));
        r.sortInReadingOrder();
        check(r.blocks.size() == 2, "用例8e: 分离两块不合并");
    }

    printf("=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}