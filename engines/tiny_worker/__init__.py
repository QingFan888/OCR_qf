# -*- coding: utf-8 -*-
"""Umi-OCR 插件入口：PP-OCRv6_tiny（GPU 极速文字识别）。

Umi-OCR 插件控制器会扫描 plugins 目录下带 __init__.py 的包，
并读取其中的 PluginInfo 字典完成注册。
"""

from . import tiny_api
from . import tiny_config

# 插件信息：group / global_options / local_options / api_class 四项缺一不可
PluginInfo = {
    # 插件组别：目前 Umi-OCR 只支持 "ocr"
    "group": "ocr",
    # 全局配置（设置页显示）
    "global_options": tiny_config.globalOptions,
    # 局部配置（识别页显示）
    "local_options": tiny_config.localOptions,
    # 接口类，Umi-OCR 会实例化它并调用 start/stop/runPath/runBytes/runBase64
    "api_class": tiny_api.Api,
}
