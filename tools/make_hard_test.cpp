// 生成「真难」的测试图：小字 + 重模糊 + 强降对比度 + 噪声。
// 模拟手机拍屏幕/低分辨率截图场景，onnx tiny 置信度会显著下降。
// 用法：make_hard_test.exe <输出路径>
#include <opencv2/opencv.hpp>
#include <string>
#include <cstdio>
#include <random>

int main(int argc, char** argv) {
    std::string out = (argc > 1) ? argv[1] : "hard_test.png";

    cv::Mat img(240, 760, CV_8UC3, cv::Scalar(245, 245, 245));

    // 小字号（scale 0.7），模拟低分辨率截图
    cv::putText(img, "Order 55812-A", cv::Point(15, 50),
                cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(60, 60, 60), 1, cv::LINE_AA);
    cv::putText(img, "Qty: 3 x 19.99", cv::Point(15, 105),
                cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(60, 60, 60), 1, cv::LINE_AA);
    cv::putText(img, "l3gin here", cv::Point(15, 160),
                cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(60, 60, 60), 1, cv::LINE_AA);
    cv::putText(img, "TRK-8Q4Z-1190", cv::Point(15, 215),
                cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(60, 60, 60), 1, cv::LINE_AA);

    // 重模糊（模拟失焦/低分辨率）
    cv::GaussianBlur(img, img, cv::Size(9, 9), 0);
    // 强降对比度 + 亮度偏置（模拟褪色打印/屏幕反光）
    img.convertTo(img, -1, 0.42, 75);
    // 加高斯噪声（模拟压缩噪点）
    cv::RNG rng(42);
    cv::Mat noise(img.size(), CV_8UC3);
    rng.fill(noise, cv::RNG::NORMAL, 0, 12);
    img += noise;

    cv::imwrite(out, img);
    std::printf("saved %s (760x240, small+blur+lowcontrast+noise)\n", out.c_str());
    return 0;
}