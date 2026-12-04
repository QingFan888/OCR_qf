#pragma once
#include <vector>

namespace ocr_qf {
// 全屏覆盖层截图（软件自带，不再依赖 Win+Shift+S）。
// 交互：
//   - 左键单击：取该点下最顶层窗口/元素的边界矩形并截图（自动识别窗口/元素）
//   - 左键按住拖拽：框选一个矩形区域并截图
//   - Esc 或右键：取消
// 成功返回选中区域的 BMP 文件字节；取消或失败返回空 vector。
// 注意：本函数在调用线程内创建覆盖窗口并跑自己的消息循环（模态阻塞），
// 返回时覆盖窗口已销毁。
std::vector<unsigned char> captureScreenRegion();
} // namespace ocr_qf
