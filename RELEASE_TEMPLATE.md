# OCR_qf v1.0.6

> GitHub Release 正文模板（PACKAGING.md §5.4 引用）。发布时把 `{{...}}` 占位替换为实际值；
> 要点从 CHANGELOG.md 对应版本节提炼，不照抄全节。

Windows 截图 OCR / 翻译工作台：ONNX 引擎（PP-OCRv6_tiny）+ 可选 AI 复核与翻译；
GUI / CLI / HTTP / DLL 四形态共享同一内核。本次发布含识别工作台一轮界面改造、构建结构收敛与 `cmake --install` 一键打包规则。

## 亮点

- **识别工作台**：设置窗内化（图标栏侧栏 + 横排标签带）；顶部操作条（截图/粘贴图片/粘贴文本）常显、设置卡可折叠；结果卡图文对照预览（bbox 叠加 + 缩放 + 轻量编辑）；性能指标卡分三层显隐。
- **窗口与托盘**：无边框窗口 + 自绘标题栏；关闭最小化到托盘、托盘恢复修复。
- **引擎与配置**：`rec.arena_limit_mb` 默认 2048（内存上界）；AI 快捷配置（六服务商回填）；onnx 模型随包 POST_BUILD 自动拷贝。
- **构建与工程**：CMake 样板收敛（649→514 行）+ tests/ 目录迁移 + ctest 20/20 + `cmake --install` 一键打包规则；零 /W4 新增警告。
- **截图稳定性**：选区直抓替代整屏快照（省一次全屏拷贝，预览位图用后即释）；修 GetDIBits 24bit 行对齐溢出闪退。

## 下载与校验

- `OCR_qf-v1.0.6-win64.zip`（约 44MB）
- SHA256：`32A72BC1071299BE36BB4BD15D1C87689A30954635BF32F25098868A1A6974DF`

## 包内容

四形态可执行（GUI/CLI/HTTP/DLL）+ onnxruntime / onnxruntime_providers_shared / opencv_world455 运行时 + 微软雅黑与图标字体 +
PP-OCRv6_tiny 模型 + docs/ 八份文档 + ONNX_ENGINE.md；config.ini 由 config.example.ini 生成（无本机路径）。
详见包内 PACKAGING.md 与 README.md 文档索引。

## 升级说明

- 旧 config.ini 可直接沿用：缺失键按新默认回落（含 arena 2048）。
- 解压到**不含中文与空格**的路径后双击 OCR_qf.exe。

## 校验清单（发布后）

PACKAGING.md §6 死链自查 / 禁止项零命中 / 本机 AI 配置零泄漏 / 三处图标肉眼核对。