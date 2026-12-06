# 决策记录：引擎路径存「原始相对值」，仅在真正使用时解析

**日期**：2026-12-06
**版本**：v1.0.2（后续构建生效）
**状态**：已采纳（方案 A）

## 问题

设置页「引擎路径」输入框显示、且 `saveConfig` 回写的是**被解析后的绝对路径**，例如：

```
paths.onnx_model_dir=E:\Functional\...\release\OCR_qf-v1.0.2-win64\assets\models\PP-OCRv6_tiny
```

而非出厂的相对值 `assets/models/PP-OCRv6_tiny`。

### 根因链

| 环节 | 值 | 位置 |
|---|---|---|
| ① 出厂 config.ini | `paths.onnx_model_dir=assets/models/PP-OCRv6_tiny`（相对，正确） | config.ini |
| ② 加载时解析 | `loadConfig` 里 `resolvePath(exeDir(), value)` → 绝对路径 | app/main.cpp `loadConfig` |
| ③ 设置框显示 | `addInput(..., st.cfg.onnx_model_dir)` 显示绝对值 | app/main.cpp 设置卡 |
| ④ 保存时回写 | 改任意一项触发 `saveConfig`，把绝对值写回 config.ini → **污染出厂相对路径** | config/app_config.cpp `saveConfig` |

### 后果

- **可移植性破坏**：整个目录挪到别处，config.ini 仍指向旧绝对路径 → 找不到模型。
- **机器特定路径固化进配置**：设置框不直观，且每次保存都覆盖出厂相对值。

## 决策（方案 A）

**cfg 字段存「原始相对值」，只在真正使用引擎时临时 `resolvePath`。**

具体落地：

1. **`loadConfig`** 不再对 6 个引擎路径字段（`tiny_worker` / `tiny_model_dir` / `paddle_exe` / `paddle_model_dir` / `onnx_model_dir` / `onnx_runtime`）调用 `resolvePath`，`st.cfg` 保留原始值。`venv_python` 例外——它本质是机器相关的绝对路径（内置运行时或外部 venv），保留解析。
2. **新增 `resolvedEnginePaths(cfg)`**：返回一份把上述 6 字段解析成绝对路径的副本。
3. **`engineAvailable`** 内部先 `resolvedEnginePaths(cfg)` 再判存在性（可用性检测仍正确）。
4. **`doWork`** 用 `rcfg = resolvedEnginePaths(cfg)` 交给 `createOcrEngine(rcfg)` / `start(rcfg)`；`cfg`（供 UI 显示 / `saveConfig` 回写）保持原始值。

### 为什么这样选

- `saveConfig` 只写 cfg 原始值 → **出厂 config.ini 永不被绝对路径污染**，目录整体搬迁仍能运行。
- UI 设置框直接显示原始相对值（直观、可移植）。
- 真正需要绝对路径的两处（可用性检测、启动引擎）统一走 `resolvedEnginePaths`，解析逻辑集中、不重复。
- **CLI/HTTP/DLL（`core/session.cpp`）** 自身 `resolvePath(baseDir, ...)` 且从不调用 `saveConfig`，因此**不受影响**，无需改动——它们只解析内存副本，不写回 config.ini。

## 附带修复

- 已污染的 `release/OCR_qf-v1.0.2-win64/config.ini` 6 个引擎路径恢复为相对值（`venv_python` 保留外部 venv 绝对路径）。
- 重新构建 `OCR_qf.exe`（MSVC 14.51.36231，PowerShell 设置 INCLUDE/LIB/PATH 后 ninja 链接成功）。
- 重新打包 `OCR_qf-v1.0.2-win64.zip`，文件集与 CHANGELOG 描述一致（不含 `OCR_qf_diagnose.log`）。

## 边界 / 不做的事

- 不改 `venv_python` 的语义（机器相关绝对路径，保留）。
- 不引入「显示解析值但保存原始值」的双字段方案（方案 B）——那只是治标，config.ini 仍会被污染。
- 不改动 CLI/HTTP/DLL 路径解析（它们本就只解析内存副本、不污染配置）。
