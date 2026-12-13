// tools/make_repeat_test_img.cpp
// 生成「连续重复字符」测试图，用于验证 CTC 解码修复：
//   · QingFan888（末尾三个 8）
//   · 777777（六个 7）
// 这类图像在修复前会被 CTC 解码吞成单个重复字符。
// 纯 OpenCV 绘制，不依赖字体文件（用 Hershey 字体，避免系统字体差异）。
#include <opencv2/opencv.hpp>

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    const std::string outDir = (argc > 1) ? argv[1] : ".";

    // Hershey 字体：ComplexSmall / Duplex，笔画清晰、无抗锯齿歧义
    const int font = cv::FONT_HERSHEY_SIMPLEX;
    const double scale = 1.6;
    const int thick = 3;

    struct Case { const char* name; const char* text; };
    const Case cases[] = {
        { "_t_888",   "QingFan888" },
        { "_t_777",   "777777"     },
        { "_t_mixed", "aaa bbb"    },
    };

    for (const auto& c : cases) {
        // getTextSize(text, fontFace, scale, thickness, baseline) → Size
        // （OpenCV 4.5.5 无 baseline 参数的 6 参重载，用 5 参版本）
        cv::Size ts = cv::getTextSize(c.text, font, scale, thick, nullptr);
        cv::Mat img = cv::Mat::zeros(ts.height + 30, ts.width + 40, CV_8UC3);
        img.setTo(cv::Scalar(255, 255, 255));
        // 基线：putText 的 org 是文字左下角，下边距留足 descender 空间
        cv::Point org(20, ts.height + 15);
        cv::putText(img, c.text, org, font, scale, cv::Scalar(0, 0, 0), thick, cv::LINE_AA);

        const std::string path = outDir + "/" + c.name + ".png";
        if (cv::imwrite(path, img)) {
            std::printf("[OK] %s (%dx%d) text=\"%s\"\n",
                        path.c_str(), img.cols, img.rows, c.text);
        } else {
            std::printf("[FAIL] write %s\n", path.c_str());
            return 1;
        }
    }
    return 0;
}