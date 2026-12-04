# -*- coding: utf-8 -*-
"""Umi-OCR 插件接口：PP-OCRv6_tiny。

Umi-OCR 自带 Python 3.8 运行时，无法直接导入我们安装在 Python 3.13
虚拟环境中的 paddleocr 3.7。因此这里仿照官方 PaddleOCR-json 插件的做法：
启动一个常驻子进程（worker.py），通过 stdin/stdout 的 JSON 行管道通信。
模型只在 start() 时加载一次，后续识别无需重复初始化。
"""

import os
import json
import base64
import subprocess
from sys import platform as sys_platform

from .tiny_config import globalOptions, localOptions


# 优先使用项目内置轻量运行时（CPU PaddlePaddle，tools/build_runtime.py 生成）。
# 如需 GPU 速度，可在此改为外部 GPU venv 的 python.exe。
VENV_PYTHON = os.path.normpath(
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..",
                 "runtime", "python", "Scripts", "python.exe")
)
# 工作进程脚本，与本文件同目录
WORKER_SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "worker.py")


class Api:
    """Umi-OCR 要求的插件接口类。

    必须实现：start(argd) / stop() / runPath() / runBytes() / runBase64()。
    返回值统一为 {"code": 100, "data": [...]}，其中 data 的每个元素
    包含 text / score / box 三个字段，与官方插件保持一致。
    """

    def __init__(self, globalArgd):
        # 启动前先检查依赖，缺失时抛异常，Umi-OCR 会把错误信息显示在界面上
        if not os.path.exists(VENV_PYTHON):
            raise ValueError('Python 解释器不存在：%s' % VENV_PYTHON)
        if not os.path.exists(WORKER_SCRIPT):
            raise ValueError('工作进程脚本不存在：%s' % WORKER_SCRIPT)
        self.proc = None
        self.globalArgd = globalArgd or {}

    def start(self, argd):
        """启动识别工作进程并预热模型。成功返回空字符串，失败返回 [Error] 文本。"""
        # 已在运行则直接复用，避免重复加载模型
        if self.proc is not None and self.proc.poll() is None:
            return ""
        self.stop()

        try:
            startupinfo = None
            creationflags = 0
            if "win32" in sys_platform.lower():
                # Windows 下隐藏控制台窗口，避免弹出黑色 cmd 窗口
                startupinfo = subprocess.STARTUPINFO()
                startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
                startupinfo.wShowWindow = subprocess.SW_HIDE
                creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)

            self.proc = subprocess.Popen(
                [VENV_PYTHON, WORKER_SCRIPT],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                startupinfo=startupinfo,
                creationflags=creationflags,
            )
        except Exception as e:
            self.proc = None
            return "[Error] 启动识别进程失败：%s" % e

        # 把全局配置与局部配置合并后传给 worker，用于初始化模型
        config = dict(self.globalArgd)
        if argd:
            config.update(argd)
        res = self._request({"cmd": "init", "config": config})
        if res.get("code") != 100:
            self.stop()
            return "[Error] 模型初始化失败：%s" % res.get("data")
        return ""

    def stop(self):
        """停止工作进程，释放显存。"""
        if self.proc is None:
            return
        try:
            self._request({"cmd": "exit"})
        except Exception:
            pass
        try:
            if self.proc.poll() is None:
                self.proc.kill()
        except Exception:
            pass
        self.proc = None

    def _request(self, task):
        """向 worker 发送一条指令并读取一条响应。"""
        if self.proc is None or self.proc.poll() is not None:
            return {"code": 902, "data": "识别进程未运行或已退出"}
        try:
            line = json.dumps(task, ensure_ascii=True) + "\n"
            self.proc.stdin.write(line.encode("utf-8"))
            self.proc.stdin.flush()
        except Exception as e:
            return {"code": 902, "data": "写入指令失败：%s" % e}

        try:
            out = self.proc.stdout.readline().decode("utf-8", "ignore")
        except Exception as e:
            return {"code": 903, "data": "读取结果失败：%s" % e}
        if not out:
            return {"code": 902, "data": "识别进程已退出"}
        try:
            return json.loads(out)
        except Exception as e:
            return {"code": 904, "data": "解析结果失败：%s；原始内容：%s" % (e, out[:200])}

    def runPath(self, imgPath):
        """识别本地图片路径。"""
        return self._request({"cmd": "ocr", "type": "path", "path": imgPath})

    def runBytes(self, imageBytes):
        """识别图片字节流。"""
        return self.runBase64(base64.b64encode(imageBytes).decode("ascii"))

    def runBase64(self, imageBase64):
        """识别 base64 编码的图片。"""
        return self._request({"cmd": "ocr", "type": "base64", "data": imageBase64})

    def __del__(self):
        # 兜底清理，避免 Umi-OCR 退出后残留 python 子进程
        try:
            self.stop()
        except Exception:
            pass
