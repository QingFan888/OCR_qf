// 生成糊字测试图：清晰文字 → 模糊 → 低对比度，模拟 onnx tiny 难识别场景。
// 用法：make_blur_test.exe <输出路径>
// 编译：cl /EHsc /std:c++17 make_blur_test.cpp /link opencv_world455.lib
#include <opencv2/opencv.hpp>
#include <string>
#include <cstdio>

int main(int argc, char** argv) {
    std::string out = (argc > 1) ? argv[1] : "blur_test.png";

    // 白底黑字，模拟文档截图
    cv::Mat img(320, 900, CV_8UC3, cv::Scalar(255, 255, 255));

    // 画几行文字：混排中英文数字，含易混字符（l/1、O/0）
    cv::putText(img, "Invoice 2024-0381", cv::Point(20, 60),
                cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
    cv::putText(img, "Total: 1081.00", cv::Point(20, 130),
                cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
    cv::putText(img, "l0gin password", cv::Point(20, 200),
                cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
    cv::putText(img, "REF-9X2K-7741", cv::Point(20, 270),
                cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

    // 模糊 + 降对比度，制造「糊字」
    cv::GaussianBlur(img, img, cv::Size(5, 5), 0);
    img.convertTo(img, -1, 0.75, 30); // 降对比度

    cv::imwrite(out, img);
    std::printf("saved %s (900x320, blurred+low-contrast)\n", out.c_str());
    return 0;
}