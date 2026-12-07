// tools/make_lowcontrast_img.cpp
// 步骤 F 验证辅助：生成「低对比度 + 模糊 + 小字」测试图，用于制造低置信块，
// 对比 rec.enhance（灰度化 + CLAHE）开/关时低置信块二次识别的收益。
//
// 用法（build 目录下）：
//   make_lowcontrast_img.exe [输出.png] [对比度差值] [宽度] [高度] [模糊半径]
//   默认：lowcontrast.png 60 800 320 5
//
// 生成逻辑（全部可复现，无需字体文件）：
//  1. 底色 240（浅灰）；
//  2. 前景文字：灰度 240-contrast（contrast 默认 60 → 文字灰度 180，低对比度），
//     分三行（大字/中字/数字），行高约 40~50px（模拟小字）；
//  3. 高斯模糊 radius（默认 5）：模拟低分辨率截图/缩略图的文字糊化；
//  4. ±3 均匀噪声：模拟真实截图压缩噪点。
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

int main(int argc, char** argv) {
    std::string out = (argc > 1) ? argv[1] : "lowcontrast.png";
    int contrast = (argc > 2) ? std::atoi(argv[2]) : 60;
    int W = (argc > 3) ? std::atoi(argv[3]) : 800;
    int H = (argc > 4) ? std::atoi(argv[4]) : 320;
    int blur = (argc > 5) ? std::atoi(argv[5]) : 5;
    if (W < 200 || H < 100) { std::printf("size too small\n"); return 1; }
    std::srand(static_cast<unsigned>(std::time(nullptr)));

    // 底色：浅灰 240
    cv::Mat img(H, W, CV_8UC3, cv::Scalar(240, 240, 240));

    // 前景：低对比度深灰文字（灰度 240-contrast），分三行
    int fg = 240 - contrast;
    if (fg < 0) fg = 0;
    cv::putText(img, "LOW CONTRAST TEXT 2026", cv::Point(30, 70),
                cv::FONT_HERSHEY_SIMPLEX, 1.1, cv::Scalar(fg, fg, fg), 2, cv::LINE_AA);
    cv::putText(img, "OCR_qf enhance test line", cv::Point(30, 150),
                cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(fg, fg, fg), 2, cv::LINE_AA);
    cv::putText(img, "1234567890 abcdefg", cv::Point(30, 230),
                cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(fg, fg, fg), 2, cv::LINE_AA);

    // 高斯模糊：模拟低分辨率/缩略图糊化（低置信块的主要来源）
    if (blur > 0) {
        cv::Mat blurred;
        cv::GaussianBlur(img, blurred, cv::Size(blur * 2 + 1, blur * 2 + 1), 0);
        img = blurred;
    }

    // ±3 均匀噪声（模拟真实截图压缩噪点）
    for (int y = 0; y < H; ++y) {
        cv::Vec3b* row = img.ptr<cv::Vec3b>(y);
        for (int x = 0; x < W; ++x) {
            cv::Vec3b px = row[x];
            px[0] = cv::saturate_cast<uchar>(px[0] + (std::rand() % 7 - 3));
            px[1] = cv::saturate_cast<uchar>(px[1] + (std::rand() % 7 - 3));
            px[2] = cv::saturate_cast<uchar>(px[2] + (std::rand() % 7 - 3));
        }
    }

    cv::imwrite(out, img);
    std::printf("wrote %s (%dx%d contrast=%d fg_gray=%d blur=%d)\n",
                out.c_str(), W, H, contrast, fg, blur);
    return 0;
}