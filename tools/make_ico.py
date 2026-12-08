#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从源 PNG 生成多尺寸 Windows ICO 文件。

为什么需要这个脚本：
  assets/icon.ico 必须与 icon.png 同源。历史上 .ico 一直是最初的默认图标，
  而 tray.cpp 里 LoadImageW(IMAGE_ICON) 优先加载 .ico 且加载成功，导致 GDI+
  的 PNG 回退分支永不执行 —— 托盘因此长期显示默认图标。

ICO 结构（ICONDIR + 每张图一个 ICONDIRENTRY + 图像数据）：
  每张子图用 32 位 BMP（BITMAPINFOHEADER + XOR 位图 + AND 掩码）。
  AND 掩码全 0 表示「该像素完全由 XOR 位图决定」，配合 XOR 的 alpha 通道
  实现真正的透明，比全白掩码（会导致不透明黑边）正确。

缩放算法：区域平均（box filter）。相比最近邻不会丢细节，相比双线性在
缩小比例大时不会产生锯齿状混叠；对图标这种需要边缘干净的场景更合适。

用法：
  python tools/make_ico.py <输入.png> <输出.ico> [尺寸列表，默认 16 24 32 48 64 128 256]
"""

import struct
import sys
import zlib

# 默认输出尺寸：覆盖任务栏(16/20)、资源管理器(32/48)、大图标视图(256)
DEFAULT_SIZES = [16, 24, 32, 48, 64, 128, 256]


def read_png_rgb(path):
    """读取 8 位 RGB PNG，返回 (width, height, 逐行 RGB 字节)。

    只支持 color_type=2（真彩，无 alpha）与 6（真彩带 alpha），
    位深 8，非隔行。这正是本项目 icon.png 的格式。
    """
    with open(path, 'rb') as f:
        data = f.read()

    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('不是 PNG 文件')

    pos = 8
    width = height = bit_depth = color_type = None
    idat = bytearray()

    while pos < len(data):
        length = struct.unpack('>I', data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length  # 4(len) + 4(type) + body + 4(crc)

        if ctype == b'IHDR':
            width, height, bit_depth, color_type = struct.unpack('>IIBB', body[:10])
        elif ctype == b'IDAT':
            idat += body
        elif ctype == b'IEND':
            break

    if bit_depth != 8:
        raise ValueError(f'仅支持 8 位深，当前 {bit_depth}')
    if color_type not in (2, 6):
        raise ValueError(f'仅支持 color_type 2/6，当前 {color_type}')
    if color_type == 2:
        channels = 3
    else:
        channels = 4

    raw = zlib.decompress(bytes(idat))
    stride = width * channels

    # PNG 每行前置 1 字节滤波类型标记；本项目通常是 0（None），
    # 但为稳妥起见实现 Sub/up/Average/Paeth 全部 5 种。
    out = bytearray()
    prev = bytearray(stride)
    row_pos = 0
    for _ in range(height):
        filt = raw[row_pos]
        row_pos += 1
        line = bytearray(raw[row_pos:row_pos + stride])
        row_pos += stride

        if filt == 0:
            pass
        elif filt == 1:  # Sub
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif filt == 2:  # Up
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif filt == 3:  # Average
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif filt == 4:  # Paeth
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                upleft = prev[i - channels] if i >= channels else 0
                line[i] = (line[i] + paeth(left, prev[i], upleft)) & 0xFF
        else:
            raise ValueError(f'未知滤波类型 {filt}')

        out += line
        prev = line

    return width, height, channels, bytes(out)


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def resize_box(rgb, w, h, ch, new_w, new_h):
    """区域平均缩放。src 中落在目标像素网格内的源像素取平均。"""
    out = bytearray(new_w * new_h * ch)
    x_ratio = w / new_w
    y_ratio = h / new_h

    for ny in range(new_h):
        sy0 = int(ny * y_ratio)
        sy1 = max(sy0 + 1, int((ny + 1) * y_ratio))
        sy1 = min(sy1, h)
        for nx in range(new_w):
            sx0 = int(nx * x_ratio)
            sx1 = max(sx0 + 1, int((nx + 1) * x_ratio))
            sx1 = min(sx1, w)
            acc = [0] * ch
            count = 0
            for sy in range(sy0, sy1):
                base = (sy * w + sx0) * ch
                for sx in range(sx0, sx1):
                    off = base + (sx - sx0) * ch
                    for c in range(ch):
                        acc[c] += rgb[off + c]
                    count += 1
            if count == 0:
                count = 1
            dst = (ny * new_w + nx) * ch
            for c in range(ch):
                out[dst + c] = acc[c] // count
    return bytes(out)


def make_dib(rgb, ch, size):
    """构造 32 位 BMP 图像数据（BITMAPINFOHEADER + XOR + AND 掩码）。

    XOR 位图按 BGRA 存储（Windows BMP 是 BGR 序），alpha 置 255 表示不透明；
    源图无 alpha 通道时整体不透明，有则沿用。
    AND 掩码全 0：Windows 规定 AND=0 的像素完全采用 XOR 的颜色与 alpha。
    行序自下而上（bottom-up），故 bV5Height 取正值由头部字段表达。
    """
    has_alpha = (ch == 4)

    # BITMAPINFOHEADER：高度是 XOR 位图 + AND 掩码的总高，故为 2 倍
    hdr = struct.pack('<IiiHHIIiiII',
                      40,             # biSize
                      size,           # biWidth
                      size * 2,       # biHeight（XOR + AND）
                      1,              # biPlanes
                      32,             # biBitCount
                      0,              # biCompression = BI_RGB
                      0,              # biSizeImage（BI_RGB 可为 0）
                      0, 0, 0, 0)

    # XOR 位图：自下而上逐行
    xor_rows = bytearray()
    row_bytes = size * 4
    for y in range(size - 1, -1, -1):
        row = bytearray()
        for x in range(size):
            src = (y * size + x) * ch
            b = rgb[src + 0] if ch == 3 else rgb[src + 2]
            g = rgb[src + 1]
            r = rgb[src + 2] if ch == 3 else rgb[src + 0]
            a = 255 if not has_alpha else rgb[src + 3]
            row += bytes((b, g, r, a))
        xor_rows += row

    # AND 掩码：1 bpp，全 0，行按 4 字节对齐
    mask_stride = ((size + 31) // 32) * 4
    and_rows = bytes(mask_stride * size)

    return hdr + bytes(xor_rows) + and_rows


def build_ico(images):
    """images: [(size, dib_bytes), ...] → 完整 ICO 文件字节。"""
    count = len(images)
    header = struct.pack('<HHH', 0, 1, count)  # 保留字=0，类型=1(图标)，数量

    # 目录项从文件头之后开始排，每张图偏移需累加
    entries = bytearray()
    payload = bytearray()
    offset = len(header) + count * 16

    for size, dib in images:
        # 尺寸 >255 时在目录项里记 0（ICO 规范用 1 字节表示，256 写作 0）
        w = 0 if size >= 256 else size
        h = 0 if size >= 256 else size
        entries += struct.pack('<BBBBHHII',
                               w,      # 宽
                               h,      # 高
                               0,      # 调色板颜色数（真彩为 0）
                               0,      # 保留
                               1,      # 颜色平面
                               32,     # 位深
                               len(dib),
                               offset)
        payload += dib
        offset += len(dib)

    return bytes(header) + bytes(entries) + bytes(payload)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1

    src, dst = sys.argv[1], sys.argv[2]
    sizes = [int(x) for x in sys.argv[3:]] if len(sys.argv) > 3 else DEFAULT_SIZES

    w, h, ch, rgb = read_png_rgb(src)
    print(f'源图：{w}x{h}，通道 {ch}')

    images = []
    for s in sizes:
        resized = resize_box(rgb, w, h, ch, s, s)
        dib = make_dib(resized, ch, s)
        images.append((s, dib))
        print(f'  生成 {s}x{s}，DIB {len(dib)} 字节')

    ico = build_ico(images)
    with open(dst, 'wb') as f:
        f.write(ico)
    print(f'输出：{dst}，共 {len(ico)} 字节，{len(images)} 张子图')
    return 0


if __name__ == '__main__':
    sys.exit(main())