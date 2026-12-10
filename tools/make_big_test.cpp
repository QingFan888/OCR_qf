// tools/make_big_test.cpp
// 生成「大区域截图」模拟图：指定宽高，铺满多行文字（Hershey 字体），
// 用于复现大区域识别时 ORT arena 暴涨的场景（内存排查 2026-12-10）。
// 用法：make_big_test.exe <输出.png> [宽] [高]
#include <opencv2/opencv.hpp>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    std::string out = (argc > 1) ? argv[1] : "big_test.png";
    int W = (argc > 2) ? std::atoi(argv[2]) : 2559;
    int H = (argc > 3) ? std::atoi(argv[3]) : 1425;

    cv::Mat img(H, W, CV_8UC3, cv::Scalar(250, 250, 250));
    const int font = cv::FONT_HERSHEY_SIMPLEX;
    const double scale = 0.8;
    const int thick = 2;
    const int lineH = 48;
    int y = 40;
    int row = 0;
    while (y + lineH < H - 20) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
            "Row %03d  Order 55812-A  Qty 3 x 19.99  TRK-8Q4Z-1190  total 59.97", row);
        cv::putText(img, buf, cv::Point(20, y), font, scale,
                    cv::Scalar(50, 50, 50), thick, cv::LINE_AA);
        y += lineH;
        ++row;
    }
    if (!cv::imwrite(out, img)) {
        std::printf("[FAIL] write %s\n", out.c_str());
        return 1;
    }
    std::printf("[OK] %s (%dx%d, %d rows)\n", out.c_str(), W, H, row);
    return 0;
}