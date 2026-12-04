# -*- coding: utf-8 -*-
"""构建 OCR_qf 内置轻量 Python 运行时。

不做的事：
    不复制 3GB 源 venv 中的 NVIDIA CUDA/cuDNN 目录，也不复制 GPU 版 paddle。

做的事：
    1. 复制基础 Python 解释器与标准库；
    2. 复制 PaddleOCR / PaddleX 实际会导入的第三方包；
    3. 用 CPU 版 PaddlePaddle 3.3.0 替换 GPU 版；
    4. 验证 from paddleocr import PaddleOCR 可用。

结果目录默认：OCR_qf/runtime/python
默认解释器入口：runtime/python/Scripts/python.exe
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

WHEEL_VERSION = "3.3.0"
WHEEL_NAME = f"paddlepaddle-{WHEEL_VERSION}-cp313-cp313-win_amd64.whl"
WHEEL_URL = f"https://pypi.org/pypi/paddlepaddle/{WHEEL_VERSION}/json"

# 这些包占空间但不参与 PaddleOCR 导入；GPU CUDA 库与 GPU 版 paddle 必须排除。
# 注意：setuptools 必须保留（paddle 导入链依赖它），pip/wheel 排除。
SKIP_NAMES = {
    "pip", "wheel", "__pycache__",
    "paddle",               # paddle/ 目录由 CPU wheel 提供（精确名，不伤 paddleocr/paddlex）
    "paddlepaddle_gpu",     # GPU 版 paddle 的 dist-info 由 CPU wheel 替换
    "pip-", "wheel-",
}
SKIP_PREFIXES = (
    "nvidia", "nvidia_",
    "paddlepaddle-",        # 仅 GPU 版 dist-info（paddlepaddle_gpu-...）
)


def parse_args():
    root = Path(__file__).resolve().parent.parent
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--project-root", type=Path, default=root)
    p.add_argument("--source-venv", type=Path,
                   default=Path(r"E:/Functional/ppocr_venv"))
    p.add_argument("--base-python", type=Path, default=None,
                   help="基础 Python 安装目录；默认从源 venv 的 pyvenv.cfg 读取")
    p.add_argument("--wheel", type=Path, default=None,
                   help="CPU paddlepaddle wheel；不传则自动下载")
    p.add_argument("--force", action="store_true",
                   help="目标目录已存在时先删除")
    return p.parse_args()


def base_python_from_venv(venv):
    cfg = venv / "pyvenv.cfg"
    if cfg.exists():
        for line in cfg.read_text(encoding="utf-8", errors="ignore").splitlines():
            if line.strip().startswith("home"):
                return Path(line.split("=", 1)[1].strip())
    raise RuntimeError(f"无法从 {cfg} 读取基础 Python 路径，请用 --base-python 指定")


def dir_size(path):
    if not path.exists():
        return 0
    return sum(f.stat().st_size for f in path.rglob("*") if f.is_file())


def human(n):
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024:
            return f"{n:.1f}{unit}"
        n /= 1024
    return f"{n:.1f}TB"


def prepare_wheel(destination, explicit):
    if explicit:
        if not explicit.exists():
            raise FileNotFoundError(explicit)
        return explicit

    cached = destination / WHEEL_NAME
    if cached.exists():
        return cached

    destination.mkdir(parents=True, exist_ok=True)
    print(f"[下载] CPU PaddlePaddle {WHEEL_VERSION} ...")
    with urllib.request.urlopen(WHEEL_URL, timeout=60) as resp:
        meta = json.load(resp)
    url = None
    for item in meta["urls"]:
        if item["filename"] == WHEEL_NAME:
            url = item["url"]
            break
    if not url:
        raise RuntimeError(f"PyPI 中未找到 {WHEEL_NAME}")

    tmp = cached.with_suffix(".part")
    urllib.request.urlretrieve(url, tmp)
    tmp.replace(cached)
    return cached


def copy_base_python(base, target):
    print(f"[复制] 基础 Python：{base}")
    target.mkdir(parents=True, exist_ok=True)
    scripts = target / "Scripts"
    scripts.mkdir(parents=True, exist_ok=True)

    # 标准 venv 布局：python.exe 在 Scripts/，pyvenv.cfg 在上一级。
    for name in (
        "python.exe", "python3.dll", "pythonw.exe",
        "python313.dll", "vcruntime140.dll", "vcruntime140_1.dll",
    ):
        src = base / name
        if src.exists():
            shutil.copy2(src, scripts / name)
    if (base / "LICENSE.txt").exists():
        shutil.copy2(base / "LICENSE.txt", target / "LICENSE.txt")

    lib_ignore = shutil.ignore_patterns("site-packages", "__pycache__", "*.pyc")
    shutil.copytree(base / "Lib", target / "Lib",
                    dirs_exist_ok=True, ignore=lib_ignore)
    shutil.copytree(base / "DLLs", target / "DLLs",
                    dirs_exist_ok=True, ignore=shutil.ignore_patterns("__pycache__"))
    if (base / "libs").exists():
        shutil.copytree(base / "libs", target / "libs", dirs_exist_ok=True)

    # sys.prefix 将指向 pyvenv.cfg 所在目录，site-packages 落在 Lib/site-packages。
    (target / "pyvenv.cfg").write_text(
        f"home = {target}\n"
        f"include-system-site-packages = false\n"
        f"version = 3.13.14\n",
        encoding="utf-8",
    )


def copy_site_packages(source_venv, target):
    src = source_venv / "Lib" / "site-packages"
    dst = target / "Lib" / "site-packages"
    if not src.exists():
        raise FileNotFoundError(src)
    dst.mkdir(parents=True, exist_ok=True)

    print(f"[复制] 第三方包：{src}")
    copied = 0
    for item in src.iterdir():
        name = item.name
        if name in SKIP_NAMES or name.startswith(SKIP_PREFIXES):
            continue
        if item.is_dir():
            shutil.copytree(item, dst / name, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        elif item.is_file() and not name.endswith(".pyc"):
            shutil.copy2(item, dst / name)
        copied += 1
    print(f"[完成] 已复制 {copied} 个包/文件")


def install_cpu_paddle(wheel, target):
    sp = target / "Lib" / "site-packages"
    print(f"[安装] CPU PaddlePaddle：{wheel}")
    with zipfile.ZipFile(wheel) as zf:
        zf.extractall(sp)


def verify(target):
    code = (
        "import os, paddle, sys; os.environ['CUDA_VISIBLE_DEVICES']='-1'; "
        "from paddleocr import PaddleOCR; "
        "print('paddle=' + paddle.__version__); "
        "print('paddleocr import OK')"
    )
    print("[验证] 导入 PaddleOCR ...")
    proc = subprocess.run(
        [str(target / "Scripts" / "python.exe"), "-c", code],
        text=True, capture_output=True, timeout=300,
        env={**os.environ, "CUDA_VISIBLE_DEVICES": "-1"},
    )
    print(proc.stdout.strip())
    if proc.returncode != 0:
        print(proc.stderr.strip())
        raise RuntimeError("轻量运行时验证失败")
    return True


def main():
    args = parse_args()
    root = args.project_root.resolve()
    source_venv = args.source_venv.resolve()
    target = root / "runtime" / "python"

    if target.exists():
        if not args.force:
            print(f"目标已存在，增量更新：{target}")
        else:
            print(f"[清理] {target}")
            shutil.rmtree(target)

    base = (args.base_python or base_python_from_venv(source_venv)).resolve()
    if not base.exists():
        raise FileNotFoundError(base)

    copy_base_python(base, target)
    copy_site_packages(source_venv, target)

    wheel_dir = root / "build" / "_wheels"
    wheel = prepare_wheel(wheel_dir, args.wheel)
    install_cpu_paddle(wheel, target)
    verify(target)

    total = dir_size(target)
    print(f"[完成] 轻量运行时：{target}")
    print(f"[体积] {human(total)}（源 venv 约 3.0GB，主要为 NVIDIA CUDA 库）")
    print("[提示] 如要用回外部 GPU 环境，改 config.ini 的 paths.venv_python 即可。")


if __name__ == "__main__":
    main()
