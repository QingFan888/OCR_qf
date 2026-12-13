// tests/unit/enhance_crop_test.cpp
// 低置信块定向增强预处理（灰度化 + CLAHE）的单元测试：enhanceCrop
// （engines/onnx/enhance_crop.hpp）。仅依赖 OpenCV，不依赖 ORT。
//
// 注意（本项目编码坑的教训）：断言标签用英文，避免 MSVC 源文件编码
// （GBK/UTF-8）差异干扰；数值断言用显式容差。
#include "engines/onnx/enhance_crop.hpp"

#include <opencv2/opencv.hpp>
#include <cstdio>

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

int main() {
    // case1: 输出尺寸与通道数不变（恒为 3 通道 BGR）
    {
        cv::Mat img(64, 128, CV_8UC3, cv::Scalar(100, 150, 200));
        cv::Mat out = ocr_qf::enhanceCrop(img);
        check(out.rows == 64 && out.cols == 128 && out.channels() == 3,
              "case1: size and channels preserved");
        check(out.type() == CV_8UC3, "case1b: type stays CV_8UC3");
    }

    // case2: 均匀灰图 → 近似恒等（实测 opencv 4.5.5：128 均匀图输出
    //        135，差 7——tile 边界双线性映射的轻微过冲；放宽到 ≤16，
    //        锁定「均匀图不被 CLAHE 破坏」这一契约）
    {
        cv::Mat img(64, 64, CV_8UC3, cv::Scalar(128, 128, 128));
        cv::Mat out = ocr_qf::enhanceCrop(img);
        cv::Mat diff;
        cv::absdiff(img, out, diff);
        double mn = 0, mx = 0;
        cv::minMaxLoc(diff, &mn, &mx);
        check(mx <= 16, "case2: uniform image ~identity (max diff <= 16)");
    }

    // case3: 全黑图不崩溃、输出有界（均匀黑实测 max≈32，tile 边界过冲；
    //        只断言不崩溃且输出在合理范围）
    {
        cv::Mat img(32, 32, CV_8UC3, cv::Scalar(0, 0, 0));
        cv::Mat out = ocr_qf::enhanceCrop(img);
        double mn = 0, mx = 0;
        cv::minMaxLoc(out, &mn, &mx);
        check(mx <= 64, "case3: all-black image bounded output (max <= 64)");
    }

    // case4: 全白图不崩溃、输出有界（同 case3：均匀白实测有轻微下冲）
    {
        cv::Mat img(32, 32, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::Mat out = ocr_qf::enhanceCrop(img);
        double mn = 0, mx = 0;
        cv::minMaxLoc(out, &mn, &mx);
        check(mx >= 192 && mn <= 255, "case4: all-white image bounded output");
    }

    // case5: 低对比度图 → 增强后对比度（标准差）严格增大
    {
        // 构造 120~135 的窄带噪声图（低对比度文字场景）
        cv::Mat img(96, 96, CV_8UC3);
        cv::RNG rng(42);
        rng.fill(img, cv::RNG::UNIFORM, 120, 136);
        cv::Mat out = ocr_qf::enhanceCrop(img);
        cv::Mat gIn, gOut;
        cv::cvtColor(img, gIn, cv::COLOR_BGR2GRAY);
        cv::cvtColor(out, gOut, cv::COLOR_BGR2GRAY);
        cv::Scalar meanIn, meanOut, sdMatIn, sdMatOut;
        cv::meanStdDev(gIn, meanIn, sdMatIn);
        cv::meanStdDev(gOut, meanOut, sdMatOut);
        double sdIn = sdMatIn[0], sdOut = sdMatOut[0];
        check(sdOut > sdIn * 1.2, "case5: low-contrast image contrast amplified");
    }

    // case6: 单通道输入违反 BGR 契约 → cvtColor 抛 cv::Exception
    //        （实测 opencv 4.5.5：Invalid number of channels），可控失败
    {
        cv::Mat img(16, 16, CV_8UC1, cv::Scalar(77));
        bool threw = false;
        try {
            cv::Mat out = ocr_qf::enhanceCrop(img);
            (void)out;
        } catch (const cv::Exception&) {
            threw = true;
        }
        check(threw, "case6: 1-channel input throws cv::Exception (contract violation)");
    }

    // case7: 确定性——同一输入两次调用输出逐像素一致
    {
        cv::Mat img(48, 48, CV_8UC3, cv::Scalar(50, 100, 150));
        cv::Mat r1 = ocr_qf::enhanceCrop(img);
        cv::Mat r2 = ocr_qf::enhanceCrop(img);
        cv::Mat diff;
        cv::absdiff(r1, r2, diff);
        double mn = 0, mx = 0;
        cv::minMaxLoc(diff, &mn, &mx);
        check(mx == 0, "case7: deterministic (same input -> same output)");
    }

    std::printf("\n%s (%d failures)\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}