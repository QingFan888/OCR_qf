# -*- coding: utf-8 -*-
"""PP-OCRv6_tiny 识别工作进程。

运行在与 Umi-OCR 不同的 Python 3.13 虚拟环境中，通过标准输入/输出
以「每行一个 JSON」的协议与插件通信。常驻运行，模型只加载一次。

协议（请求 -> 响应）：
    {"cmd":"ping"}                          -> {"code":100,"data":"pong"}
    {"cmd":"init","config":{...}}           -> {"code":100,"data":"ready"}
    {"cmd":"ocr","type":"path","path":...}  -> {"code":100,"data":[{text,score,box}]}
    {"cmd":"ocr","type":"base64","data":...}-> 同上
    {"cmd":"exit"}                          -> {"code":100,"data":"bye"}

code: 100 成功 / 101 无文字 / 9xx 失败。
"""

import sys
import os
import json
import base64
import tempfile
import traceback

# 关键：真正的管道输出保存在 _pipe_out，其余日志一律改道 stderr。
# PaddleOCR / PaddlePaddle 会往 stdout 打印模型信息，若不重定向会污染 JSON 协议。
_pipe_out = sys.stdout
sys.stdout = sys.stderr

from paddleocr import PaddleOCR


def _patch_disable_mkldnn_cpu():
    """CPU 下强制走 paddle native 推理路径（禁用 oneDNN/mkldnn）。

    原因：CPU 版 PaddlePaddle 3.3.x 在 oneDNN + PIR 新 IR 下加载 PP-OCRv6 模型
    会抛 `ConvertPirAttribute2RuntimeAttribute not support [ArrayAttribute<DoubleAttribute>]`，
    导致识别失败；GPU 版走 CUDA 后端不受影响。native 路径（disable_mkldnn）可正常识别，
    代价是 CPU 上略慢于 oneDNN，但 tiny 模型本身极快，影响可忽略。
    """
    try:
        import paddlex.inference.models.runners.paddle_static.runner as _runner
        if getattr(_runner, "_qf_patched", False):
            return
        orig_create = _runner.PaddleStaticRunner._create

        def _patched(self):
            self._config["run_mode"] = "paddle"
            return orig_create(self)

        _runner.PaddleStaticRunner._create = _patched
        _runner._qf_patched = True
    except Exception:
        # 补丁失败不影响 GPU 路径，仅 CPU 会回退到默认（可能触发 oneDNN bug）
        pass


# 模型目录已内置到项目 assets/models/PP-OCRv6_tiny 下，按本文件位置相对定位。
# 通过显式路径加载，不依赖 paddlex 默认用户缓存；项目整体搬移时无需改动。
_HERE = os.path.dirname(os.path.abspath(__file__))
MODEL_ROOT = os.path.normpath(
    os.path.join(_HERE, "..", "..", "assets", "models", "PP-OCRv6_tiny")
)
DET_DIR = os.path.join(MODEL_ROOT, "det")
REC_DIR = os.path.join(MODEL_ROOT, "rec")

# 模型实例，延迟到 init 指令时创建
_ocr = None


def _log(msg):
    """写日志到 stderr，绝不混入管道协议。"""
    try:
        sys.stderr.write("[PPOCRv6_tiny worker] %s\n" % msg)
        sys.stderr.flush()
    except Exception:
        pass


def _reply(obj):
    """向插件返回一条 JSON 结果。

    ensure_ascii=True 保证输出为纯 ASCII，规避 Windows 控制台编码差异；
    Umi-OCR 端 json.loads 会自动还原中文。
    """
    _pipe_out.write(json.dumps(obj, ensure_ascii=True) + "\n")
    _pipe_out.flush()


def _init_ocr(config):
    """创建（或复用）PaddleOCR 识别器。config 来自插件的全局配置。"""
    global _ocr
    if _ocr is not None:
        return

    device = config.get("device", "gpu:0")
    try:
        thresh = float(config.get("text_rec_score_thresh", 0.0))
    except (TypeError, ValueError):
        thresh = 0.0

    # CPU 下强制 native 路径，规避 CPU oneDNN+PIR 的 PIR 属性转换 bug
    _patch_disable_mkldnn_cpu()

    # 只开「检测 + 识别」两段；关掉方向分类与曲面矫正，追求最快速度
    # 用 *_model_dir 显式指定模型路径，避免依赖 paddlex 默认缓存位置
    _ocr = PaddleOCR(
        text_detection_model_name="PP-OCRv6_tiny_det",
        text_detection_model_dir=DET_DIR,
        text_recognition_model_name="PP-OCRv6_tiny_rec",
        text_recognition_model_dir=REC_DIR,
        use_doc_orientation_classify=False,
        use_doc_unwarping=False,
        use_textline_orientation=False,
        text_rec_score_thresh=thresh,
        device=device,
    )
    _log("模型已就绪，device=%s thresh=%s" % (device, thresh))


def _do_ocr(task):
    """识别一张图片，并把 PaddleOCR 结果转换为 Umi-OCR 的文本块格式。"""
    tmp_path = None
    try:
        image_type = task.get("type", "path")
        if image_type == "path":
            # 路径模式：直接把 Umi-OCR 传来的图片路径交给 PaddleOCR
            image = task.get("path", "")
            if not image:
                _reply({"code": 901, "data": "图片路径为空"})
                return
        else:
            # base64 / bytes 模式：先落临时文件再识别，避免依赖内存数据接口
            b64 = task.get("data", "")
            if not b64:
                _reply({"code": 901, "data": "图片数据为空"})
                return
            raw = base64.b64decode(b64)
            fd, tmp_path = tempfile.mkstemp(prefix="umiocr_v6_", suffix=".png")
            with os.fdopen(fd, "wb") as f:
                f.write(raw)
            image = tmp_path

        results = _ocr.predict(image)

        # PaddleOCR 3.x：rec_texts / rec_scores / rec_polys 三个列表一一对应，
        # rec_polys 中每一项是 4x2 的四边形顶点坐标。
        blocks = []
        for result in results or []:
            texts = result.get("rec_texts", []) or []
            scores = result.get("rec_scores", []) or []
            polys = result.get("rec_polys", []) or []
            for text, score, poly in zip(texts, scores, polys):
                box = [[int(x), int(y)] for x, y in poly]
                blocks.append(
                    {"text": str(text), "score": float(score), "box": box}
                )

        if blocks:
            _reply({"code": 100, "data": blocks})
        else:
            # Umi-OCR 约定：101 表示图片中无文字
            _reply({"code": 101, "data": "无文字"})
    except Exception as e:
        _log("识别失败：%s" % traceback.format_exc())
        _reply({"code": 901, "data": str(e)})
    finally:
        # 清理 base64 模式产生的临时文件
        if tmp_path and os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except Exception:
                pass


def main():
    _log("工作进程启动，pid=%d" % os.getpid())
    # 逐行读取插件发来的指令；worker 崩溃时 readline 返回空串，循环自然结束
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            task = json.loads(line)
        except Exception as e:
            _reply({"code": 900, "data": "指令 JSON 解析失败：%s" % e})
            continue

        cmd = task.get("cmd")
        if cmd == "ping":
            _reply({"code": 100, "data": "pong"})
        elif cmd == "init":
            try:
                _init_ocr(task.get("config", {}))
                _reply({"code": 100, "data": "ready"})
            except Exception as e:
                _log("初始化失败：%s" % traceback.format_exc())
                _reply({"code": 901, "data": str(e)})
        elif cmd == "ocr":
            _do_ocr(task)
        elif cmd == "exit":
            _reply({"code": 100, "data": "bye"})
            break
        else:
            _reply({"code": 900, "data": "未知指令：%s" % cmd})
    _log("工作进程退出")


if __name__ == "__main__":
    main()
