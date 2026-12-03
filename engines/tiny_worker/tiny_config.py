# -*- coding: utf-8 -*-
"""PPOCRv6_tiny 插件的配置项定义。

配置格式遵循 Umi-OCR 插件协议：
    global_options —— 应用到所有识别任务的全局设置
    local_options  —— 每次识别任务可单独覆盖的局部设置
"""

globalOptions = {
    "title": "PP-OCRv6_tiny（GPU 极速）",
    "type": "group",
    "device": {
        "title": "运行设备",
        "optionsList": [
            ["gpu:0", "GPU（RTX 5070）"],
            ["cpu", "CPU（备用）"],
        ],
        "default": "gpu:0",
        "toolTip": "GPU 模式下识别速度最快；仅在显卡不可用时选 CPU。",
    },
    "text_rec_score_thresh": {
        "title": "置信度阈值",
        "default": 0.0,
        "min": 0.0,
        "toolTip": "低于该阈值的识别结果将被丢弃。0 表示全部保留。",
    },
}

localOptions = {
    "title": "文字识别（PP-OCRv6_tiny）",
    "type": "group",
}
