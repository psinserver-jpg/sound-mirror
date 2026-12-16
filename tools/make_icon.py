#!/usr/bin/env python3
"""SoundMirror 아이콘(src/app/icon.ico)을 만든다.

그림: 둥근 사각형(남색 #1E3A8A) 위에 흰 스피커를 두고, 양쪽으로 퍼지는 파동을 두 겹씩 그린다
(왼쪽은 흰색, 오른쪽은 하늘색 #38BDF8). 한 소리가 두 장치로 나가는 모습을 뜻한다.

크기 16·24·32·48·64·128·256을 한 .ico에 담는다.
- 크기마다 8배로 크게 그린 뒤 줄여서 가장자리를 부드럽게 한다.
- 16은 트레이에서 흐려지지 않도록 픽셀 단위로 직접 찍고, 24는 픽셀 격자에 맞춘 치수를 쓴다.
- 256은 PNG로, 나머지는 32비트 BMP(+AND 마스크)로 넣는다. 윈도우 리소스에서 가장 무난한 조합이다.

사용법:
  python3 tools/make_icon.py                       # src/app/icon.ico 생성
  python3 tools/make_icon.py --preview 미리보기.png  # 모든 크기를 나란히 그린 확인용 그림도 저장
"""

import argparse
import io
import math
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw

NAVY = (0x1E, 0x3A, 0x8A, 255)
WHITE = (255, 255, 255, 255)
SKY = (0x38, 0xBD, 0xF8, 255)

SIZES = [16, 24, 32, 48, 64, 128, 256]
SUPERSAMPLE = 8

REPO_ROOT = Path(__file__).resolve().parent.parent
ICON_PATH = REPO_ROOT / "src" / "app" / "icon.ico"


def _arc_with_round_caps(draw, cx, cy, radius, start_deg, end_deg, width, color):
    """중심 (cx, cy), 반지름 radius(선 중심)인 호를 끝이 둥글게 그린다. 각도는 3시 방향 0도, 시계 방향."""
    half = width / 2.0
    bbox = [cx - radius - half, cy - radius - half, cx + radius + half, cy + radius + half]
    draw.arc(bbox, start=start_deg, end=end_deg, fill=color, width=max(1, int(round(width))))
    for deg in (start_deg, end_deg):
        rad = math.radians(deg)
        ex = cx + radius * math.cos(rad)
        ey = cy + radius * math.sin(rad)
        draw.ellipse([ex - half, ey - half, ex + half, ey + half], fill=color)


# 16픽셀은 트레이에서 가장 자주 보이는 크기라 곡선 대신 픽셀 단위로 직접 찍는다.
# 문자: W 흰색, w 흰색 반, S 하늘색, s 하늘색 반, . 남색(스피커 구멍), + 남색 반(작은 트위터), 공백은 바탕 그대로
PIXELS_16 = [
    "                ",  # 0
    "                ",  # 1
    "                ",  # 2
    "                ",  # 3
    "   w  wWWw  s   ",  # 4
    "  W   WWWW   S  ",  # 5
    "  W W W++W S S  ",  # 6
    "  W W WWWW S S  ",  # 7
    "  W W W..W S S  ",  # 8
    "  W W W..W S S  ",  # 9
    "  W   WWWW   S  ",  # 10
    "   w  wWWw  s   ",  # 11
    "                ",  # 12
    "                ",  # 13
    "                ",  # 14
    "                ",  # 15
]


def _mix(a, b, t):
    """색 a를 비율 t로 색 b 위에 섞는다."""
    return tuple(int(round(a[i] * t + b[i] * (1.0 - t))) for i in range(3)) + (255,)


PIXEL_COLORS = {
    "W": WHITE,
    "w": _mix(WHITE, NAVY, 0.5),
    "S": SKY,
    "s": _mix(SKY, NAVY, 0.5),
    ".": NAVY,
    "+": _mix(NAVY, WHITE, 0.6),
}


def layout(size):
    """크기별 도형 치수(목표 크기의 픽셀 단위). 24는 픽셀 격자에 맞춰 따로 정했다. 16은 PIXELS_16을 쓴다."""
    if size == 24:
        return dict(inset=0, radius=4.5, box_hw=3.0, box_hh=6.5, box_r=1.2,
                    woofer_r=1.75, woofer_dy=2.0, cap_r=0.0, tweeter_r=0.85, tweeter_dy=-2.9,
                    r1=5.25, r2=8.25, stroke=1.5, span=42)
    s = float(size)
    return dict(inset=round(s / 32.0), radius=s * 0.22, box_hw=s * 0.14, box_hh=s * 0.23, box_r=s * 0.07,
                woofer_r=s * 0.092, woofer_dy=s * 0.075, cap_r=s * 0.034, tweeter_r=s * 0.034,
                tweeter_dy=-s * 0.125, r1=s * 0.235, r2=s * 0.345, stroke=s * 0.055, span=38)


def _paint_pixels(img, rows):
    """바탕 위에 픽셀 그림(rows)을 덮어 찍는다."""
    pixels = img.load()
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch != " ":
                pixels[x, y] = PIXEL_COLORS[ch]
    return img


def render(size):
    """size×size RGBA 아이콘 한 장을 그린다."""
    canvas = size * SUPERSAMPLE
    img = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    g = layout(size)

    def px(value):
        # 목표 크기의 픽셀 단위를 큰 캔버스 단위로
        return value * SUPERSAMPLE

    def circle(cx, cy, r, color):
        draw.ellipse([cx - px(r), cy - px(r), cx + px(r), cy + px(r)], fill=color)

    # 1) 바탕: 둥근 사각형
    inset = g["inset"]
    draw.rounded_rectangle(
        [px(inset), px(inset), px(size - inset) - 1, px(size - inset) - 1],
        radius=px(g["radius"]),
        fill=NAVY,
    )

    if size == 16:
        return _paint_pixels(img.resize((size, size), Image.Resampling.BOX), PIXELS_16)

    cx = px(size / 2.0)
    cy = px(size / 2.0)

    # 2) 스피커 통(앞에서 본 모습): 흰 둥근 직사각형
    draw.rounded_rectangle(
        [cx - px(g["box_hw"]), cy - px(g["box_hh"]), cx + px(g["box_hw"]) - 1, cy + px(g["box_hh"]) - 1],
        radius=px(g["box_r"]),
        fill=WHITE,
    )

    # 3) 진동판(남색 원)과 가운데 흰 점, 위쪽 작은 트위터. 작은 크기에서는 잔 무늬를 뺀다
    woofer_y = cy + px(g["woofer_dy"])
    circle(cx, woofer_y, g["woofer_r"], NAVY)
    if g["cap_r"] > 0:
        circle(cx, woofer_y, g["cap_r"], WHITE)
    if g["tweeter_r"] > 0:
        circle(cx, cy + px(g["tweeter_dy"]), g["tweeter_r"], NAVY)

    # 4) 파동: 양쪽으로 두 겹 (왼쪽 흰색, 오른쪽 하늘색)
    span = g["span"]
    for r in (g["r1"], g["r2"]):
        _arc_with_round_caps(draw, cx, cy, px(r), -span, span, px(g["stroke"]), SKY)
        _arc_with_round_caps(draw, cx, cy, px(r), 180 - span, 180 + span, px(g["stroke"]), WHITE)

    # 8배 캔버스를 정수 배율로 줄이므로 BOX(면적 평균)가 번짐 없이 가장 정확하다
    return img.resize((size, size), Image.Resampling.BOX)


def _bmp_entry(img):
    """32비트 BGRA DIB(아래에서 위로) + 1비트 AND 마스크. 아이콘 안의 BMP는 높이를 두 배로 적는다."""
    w, h = img.size
    header = struct.pack(
        "<IiiHHIIiiII",
        40,          # biSize
        w,           # biWidth
        h * 2,       # biHeight (XOR + AND)
        1,           # biPlanes
        32,          # biBitCount
        0,           # biCompression = BI_RGB
        0,           # biSizeImage (BI_RGB이면 0이어도 된다)
        0, 0,        # 해상도
        0, 0,        # 색 수
    )
    pixels = img.load()
    xor = bytearray()
    for y in range(h - 1, -1, -1):
        for x in range(w):
            r, g, b, a = pixels[x, y]
            xor += bytes((b, g, r, a))
    mask_row_bytes = ((w + 31) // 32) * 4
    and_mask = bytearray()
    for y in range(h - 1, -1, -1):
        row = bytearray(mask_row_bytes)
        for x in range(w):
            if pixels[x, y][3] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        and_mask += row
    return header + bytes(xor) + bytes(and_mask)


def _png_entry(img):
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def write_ico(path, images):
    """images: 크기 오름차순의 RGBA 이미지 목록."""
    entries = []
    for img in images:
        data = _png_entry(img) if img.size[0] >= 256 else _bmp_entry(img)
        entries.append((img.size[0], img.size[1], data))

    out = bytearray()
    out += struct.pack("<HHH", 0, 1, len(entries))  # ICONDIR: reserved, type=1(아이콘), count
    offset = 6 + 16 * len(entries)
    for w, h, data in entries:
        out += struct.pack(
            "<BBBBHHII",
            w if w < 256 else 0,  # 0은 256을 뜻한다
            h if h < 256 else 0,
            0,      # 색 수 (트루컬러는 0)
            0,      # 예약
            1,      # 평면 수
            32,     # 픽셀당 비트
            len(data),
            offset,
        )
        offset += len(data)
    for _, _, data in entries:
        out += data
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(out))


def write_preview(path, images):
    """모든 크기를 원래 크기와 4배 확대(픽셀 그대로)로 나란히 그린 확인용 그림."""
    scale = 4
    pad = 8
    width = sum(img.size[0] for img in images) + pad * (len(images) + 1)
    width = max(width, sum(min(img.size[0] * scale, 256) for img in images) + pad * (len(images) + 1))
    height = 256 + 256 + pad * 3
    sheet = Image.new("RGBA", (width, height), (240, 240, 240, 255))
    x = pad
    for img in images:
        sheet.alpha_composite(img, (x, pad))
        x += img.size[0] + pad
    x = pad
    for img in images:
        big = img.resize((min(img.size[0] * scale, 256),) * 2, Image.Resampling.NEAREST)
        sheet.alpha_composite(big, (x, 256 + pad * 2))
        x += big.size[0] + pad
    sheet.save(path)


def main(argv):
    parser = argparse.ArgumentParser(description="SoundMirror 아이콘 생성")
    parser.add_argument("--output", type=Path, default=ICON_PATH, help="만들 .ico 경로")
    parser.add_argument("--preview", type=Path, default=None, help="확인용 PNG 경로(선택)")
    args = parser.parse_args(argv)

    images = [render(s) for s in SIZES]
    write_ico(args.output, images)
    if args.preview is not None:
        write_preview(args.preview, images)
    print(f"{args.output}: {len(images)}개 크기 ({', '.join(str(s) for s in SIZES)})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
