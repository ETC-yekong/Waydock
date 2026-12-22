#!/usr/bin/env python3
"""Generate the six functional macOS-style icons used by Waydock tests.

Only functional entries are redrawn here: launcher, file managers, terminal,
settings and trash.  Third-party application icons (Edge, Lutris, VS Code,
etc.) are deliberately left to their own icons/system theme.

    python3 scripts/gen_macos_icon_pack.py

SVG generation needs no third-party packages.  Preview images need
rsvg-convert and Pillow.  Previews are WebP so the repository's global
``*.png`` ignore rule does not hide them.
"""

from __future__ import annotations

import math
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
PACK_DIR = ROOT / "assets" / "macos-icon-pack"
PREVIEW_DIR = ROOT / "assets" / "macos-icon-pack-preview"

TILE = 'x="100" y="92" width="824" height="824" rx="186"'


def tile_stops(items: list[tuple[str, str]]) -> str:
    return "".join(
        f'<stop offset="{offset}" stop-color="{color}"/>' for offset, color in items
    )


def make_svg(
    tile: list[tuple[str, str]],
    art: str,
    defs: str = "",
    *,
    gloss: float = 0.22,
    shadow_opacity: float = 0.5,
) -> str:
    """Wrap functional glyph artwork in the shared rounded-square tile."""
    border_markup = (
        '<rect x="103" y="95" width="818" height="818" rx="183.5" fill="none" '
        'stroke="#000000" stroke-opacity=".22" stroke-width="6"/>'
        '<rect x="110" y="102" width="804" height="804" rx="177" fill="none" '
        'stroke="#ffffff" stroke-opacity=".26" stroke-width="5"/>'
    )
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">
  <defs>
    <linearGradient id="tile" x1=".08" y1="0" x2=".92" y2="1">
      {tile_stops(tile)}
    </linearGradient>
    <radialGradient id="topGlow" cx=".5" cy=".04" r=".72">
      <stop offset="0" stop-color="#ffffff" stop-opacity=".34"/>
      <stop offset=".58" stop-color="#ffffff" stop-opacity=".04"/>
      <stop offset="1" stop-color="#ffffff" stop-opacity="0"/>
    </radialGradient>
    <linearGradient id="gloss" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#ffffff" stop-opacity="{gloss}"/>
      <stop offset=".42" stop-color="#ffffff" stop-opacity="{gloss * 0.16:.3f}"/>
      <stop offset=".58" stop-color="#ffffff" stop-opacity="0"/>
      <stop offset="1" stop-color="#000000" stop-opacity=".08"/>
    </linearGradient>
    <clipPath id="clip">
      <rect {TILE}/>
    </clipPath>
    <filter id="shadow" x="-25%" y="-25%" width="150%" height="168%" color-interpolation-filters="sRGB">
      <feGaussianBlur in="SourceAlpha" stdDeviation="30" result="blur"/>
      <feOffset in="blur" dx="0" dy="30"/>
    </filter>
    <filter id="gs" x="-25%" y="-25%" width="150%" height="165%" color-interpolation-filters="sRGB">
      <feGaussianBlur in="SourceAlpha" stdDeviation="12" result="blur"/>
      <feOffset in="blur" dx="0" dy="16" result="offset"/>
      <feColorMatrix in="offset" type="matrix"
        values="0 0 0 0 0  0 0 0 0 0  0 0 0 0 0  0 0 0 .3 0" result="shadow"/>
      <feMerge>
        <feMergeNode in="shadow"/>
        <feMergeNode in="SourceGraphic"/>
      </feMerge>
    </filter>
    {defs}
  </defs>

  <g filter="url(#shadow)" opacity="{shadow_opacity}">
    <rect {TILE} fill="#000000"/>
  </g>
  <rect {TILE} fill="url(#tile)"/>
  <g clip-path="url(#clip)">
    {art}
    <rect {TILE} fill="url(#topGlow)"/>
    <rect {TILE} fill="url(#gloss)"/>
    {border_markup}
  </g>
</svg>
"""


# ---------------------------------------------------------------------------
# Functional icons
# ---------------------------------------------------------------------------


def finder_svg() -> str:
    """Thunar: blue Finder-like smiling face."""
    defs = """
    <linearGradient id="face" x1="0" y1="0" x2=".85" y2="1">
      <stop offset="0" stop-color="#D9F8FF"/>
      <stop offset=".55" stop-color="#A5E8FF"/>
      <stop offset="1" stop-color="#70CEFF"/>
    </linearGradient>"""
    art = """
    <g filter="url(#gs)">
      <path d="M100 92 H552 C552 246 560 348 608 446 C656 542 692 632 672 734 C654 828 578 892 486 916 H100 Z"
            fill="url(#face)" opacity=".96"/>
      <path d="M552 92 C552 246 560 348 608 446 C656 542 692 632 672 734 C654 828 578 892 486 916"
            fill="none" stroke="#0B5BCF" stroke-opacity=".22" stroke-width="10"/>
      <rect x="386" y="316" width="84" height="192" rx="42" fill="#082F6B"/>
      <rect x="618" y="316" width="84" height="192" rx="42" fill="#082F6B"/>
      <path d="M388 600 C420 676 604 688 652 598" fill="none" stroke="#082F6B"
            stroke-width="50" stroke-linecap="round"/>
    </g>"""
    return make_svg(
        [("0", "#4FC8FF"), (".55", "#1D86F4"), ("1", "#0B5BD3")],
        art,
        defs,
        gloss=0.20,
    )


def files_svg() -> str:
    """Nautilus: warm yellow folder on a teal tile."""
    defs = """
    <linearGradient id="folderBack" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#FFFDF4"/>
      <stop offset="1" stop-color="#FFE5A0"/>
    </linearGradient>
    <linearGradient id="folderFront" x1="0" y1="0" x2=".15" y2="1">
      <stop offset="0" stop-color="#FFE77C"/>
      <stop offset=".55" stop-color="#FFC83A"/>
      <stop offset="1" stop-color="#FFAB17"/>
    </linearGradient>"""
    art = """
    <g filter="url(#gs)">
      <path d="M252 376 C252 336 282 306 322 306 H448 C472 306 492 318 506 340 L534 386
               H706 C744 386 772 414 772 452 V724 C772 760 744 788 708 788 H316
               C280 788 252 760 252 724 Z" fill="url(#folderBack)"/>
      <path d="M240 470 C240 448 258 430 280 430 H744 C766 430 784 448 784 470 V712
               C784 756 752 788 708 788 H316 C272 788 240 756 240 712 Z"
            fill="url(#folderFront)"/>
      <path d="M266 474 H756" fill="none" stroke="#FFF8D7" stroke-width="14"
            stroke-linecap="round" opacity=".78"/>
    </g>"""
    return make_svg(
        [("0", "#42DDD2"), (".55", "#14A9B8"), ("1", "#076C9A")],
        art,
        defs,
        gloss=0.22,
    )


def kitty_svg() -> str:
    """kitty: graphite terminal with prompt and traffic-light dots."""
    defs = """
    <linearGradient id="prompt" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#FFFFFF"/>
      <stop offset="1" stop-color="#DCE3EF"/>
    </linearGradient>
    <linearGradient id="cursor" x1="0" y1="0" x2="1" y2="1">
      <stop offset="0" stop-color="#A7FFD0"/>
      <stop offset="1" stop-color="#2FDF8A"/>
    </linearGradient>"""
    art = """
    <g filter="url(#gs)">
      <circle cx="222" cy="178" r="23" fill="#FF5F57"/>
      <circle cx="286" cy="178" r="23" fill="#FEBC2E"/>
      <circle cx="350" cy="178" r="23" fill="#28C840"/>
      <path d="M310 398 L444 523 L310 648" fill="none" stroke="url(#prompt)"
            stroke-width="74" stroke-linecap="round" stroke-linejoin="round"/>
      <rect x="492" y="576" width="208" height="72" rx="36" fill="url(#cursor)"/>
    </g>"""
    return make_svg(
        [("0", "#3D414C"), (".55", "#22252D"), ("1", "#0D0E12")],
        art,
        defs,
        gloss=0.18,
        shadow_opacity=0.6,
    )


def fuzzel_svg() -> str:
    """Fuzzel/launcher: three-by-three grid of colourful app tiles."""
    colors = [
        "#FF5F57", "#FEBC2E", "#34C759",
        "#0A84FF", "#BF5AF2", "#FF9F0A",
        "#5AC8FA", "#FF375F", "#30D158",
    ]
    cells = []
    size, gap, x0, y0 = 164, 40, 226, 218
    for i, color in enumerate(colors):
        row, col = divmod(i, 3)
        x = x0 + col * (size + gap)
        y = y0 + row * (size + gap)
        cells.append(
            f'<rect x="{x}" y="{y}" width="{size}" height="{size}" rx="44" fill="{color}"/>'
        )
        cells.append(
            f'<rect x="{x}" y="{y}" width="{size}" height="{size}" rx="44" fill="url(#miniGloss)"/>'
        )
    defs = """
    <linearGradient id="miniGloss" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#ffffff" stop-opacity=".34"/>
      <stop offset=".55" stop-color="#ffffff" stop-opacity="0"/>
      <stop offset="1" stop-color="#000000" stop-opacity=".14"/>
    </linearGradient>"""
    art = f'<g filter="url(#gs)">{"".join(cells)}</g>'
    return make_svg(
        [("0", "#34425E"), (".5", "#1E2A42"), ("1", "#0A111E")],
        art,
        defs,
        gloss=0.18,
        shadow_opacity=0.55,
    )


def gear_path(cx: float, cy: float, teeth: int, r_out: float, r_root: float) -> str:
    period = 2 * math.pi / teeth
    tooth = period * 0.44
    root_extra = period * 0.055
    points: list[tuple[float, float]] = []
    for i in range(teeth):
        a = i * period - math.pi / 2
        for angle, radius in (
            (a - tooth / 2, r_out),
            (a + tooth / 2, r_out),
            (a + tooth / 2 + root_extra, r_root),
            (a + period - tooth / 2 - root_extra, r_root),
        ):
            points.append((cx + math.cos(angle) * radius, cy + math.sin(angle) * radius))
    path = "M " + " L ".join(f"{x:.1f} {y:.1f}" for x, y in points) + " Z"
    # The hole is a second subpath; fill-rule="evenodd" cuts it out of the gear.
    path += (
        f" M {cx + 98} {cy} A 98 98 0 1 0 {cx - 98} {cy}"
        f" A 98 98 0 1 0 {cx + 98} {cy} Z"
    )
    return path


def settings_svg() -> str:
    """Settings: silver gear on a graphite tile."""
    defs = """
    <linearGradient id="gear" x1=".05" y1="0" x2=".75" y2="1">
      <stop offset="0" stop-color="#FFFFFF"/>
      <stop offset=".45" stop-color="#E4E9F3"/>
      <stop offset="1" stop-color="#A3AFC5"/>
    </linearGradient>"""
    art = f"""
    <g filter="url(#gs)">
      <path d="{gear_path(512, 504, 8, 254, 208)}" fill="url(#gear)" fill-rule="evenodd"
            stroke="url(#gear)" stroke-width="18" stroke-linejoin="round"/>
      <circle cx="512" cy="504" r="102" fill="none" stroke="#1C2331" stroke-opacity=".38" stroke-width="14"/>
    </g>"""
    return make_svg(
        [("0", "#929BAC"), (".55", "#5A6477"), ("1", "#272D3A")],
        art,
        defs,
        gloss=0.22,
    )


def trash_svg() -> str:
    """Trash: silver can with lid, handle and three ribs."""
    defs = """
    <linearGradient id="canLid" x1="0" y1="0" x2=".2" y2="1">
      <stop offset="0" stop-color="#FFFFFF"/>
      <stop offset=".62" stop-color="#E9EEF8"/>
      <stop offset="1" stop-color="#BFC9DB"/>
    </linearGradient>
    <linearGradient id="canBody" x1="0" y1="0" x2=".8" y2="1">
      <stop offset="0" stop-color="#FFFFFF" stop-opacity=".98"/>
      <stop offset=".5" stop-color="#E6ECF6" stop-opacity=".94"/>
      <stop offset="1" stop-color="#B4BFD2" stop-opacity=".92"/>
    </linearGradient>"""
    art = """
    <g filter="url(#gs)">
      <path d="M452 282 V236 C452 212 470 196 494 196 H530 C554 196 572 212 572 236 V282"
            fill="none" stroke="url(#canLid)" stroke-width="38" stroke-linecap="round"/>
      <rect x="292" y="268" width="440" height="64" rx="32" fill="url(#canLid)"/>
      <path d="M334 356 H690 L654 756 C650 790 624 812 592 812 H432
               C400 812 374 790 370 756 Z" fill="url(#canBody)"/>
      <g fill="none" stroke="#7D8CA5" stroke-opacity=".5" stroke-width="24" stroke-linecap="round">
        <line x1="426" y1="430" x2="432" y2="726"/>
        <line x1="512" y1="430" x2="512" y2="736"/>
        <line x1="598" y1="430" x2="592" y2="726"/>
      </g>
      <path d="M376 378 C392 382 408 384 422 385 V704 C420 742 414 768 402 790
               C386 786 376 774 372 760 Z" fill="#FFFFFF" opacity=".22"/>
    </g>"""
    return make_svg(
        [("0", "#6A768D"), (".55", "#414B5E"), ("1", "#1F2532")],
        art,
        defs,
        gloss=0.18,
        shadow_opacity=0.55,
    )


ICONS = {
    "fuzzel": (fuzzel_svg, ["launcher", "app-launcher"]),
    "org.xfce.thunar": (finder_svg, ["thunar", "file-manager"]),
    "org.gnome.Nautilus": (files_svg, ["nautilus", "files"]),
    "kitty": (kitty_svg, ["terminal"]),
    "org.gnome.Settings": (settings_svg, ["settings"]),
    "user-trash": (trash_svg, ["trash", "user-trash-full"]),
}

# Preview order groups the four tool entries, then the utilities.
PREVIEW_ORDER = [
    "fuzzel",
    "org.gnome.Nautilus",
    "org.xfce.thunar",
    "kitty",
    "org.gnome.Settings",
    "user-trash",
]


def generate_icons() -> None:
    PACK_DIR.mkdir(parents=True, exist_ok=True)
    wanted: set[str] = set()
    for name, (builder, aliases) in ICONS.items():
        wanted.add(f"{name}.svg")
        wanted.update(f"{alias}.svg" for alias in aliases)

    # Rebuilding the pack also removes icons from older revisions of this set.
    for stale in PACK_DIR.glob("*.svg"):
        if stale.name not in wanted:
            stale.unlink()

    for name, (builder, aliases) in ICONS.items():
        source = PACK_DIR / f"{name}.svg"
        source.write_text(builder(), encoding="utf-8")
        for alias in aliases:
            shutil.copyfile(source, PACK_DIR / f"{alias}.svg")
    print(
        f"Wrote {len(ICONS)} icons + {len(wanted) - len(ICONS)} aliases "
        f"to {PACK_DIR}"
    )


# ---------------------------------------------------------------------------
# Previews
# ---------------------------------------------------------------------------


def _font(size: int, bold: bool = False):
    from PIL import ImageFont

    candidates = (
        "/usr/share/fonts/noto/NotoSans-Bold.ttf"
        if bold
        else "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Bold.otf"
        if bold
        else "/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Regular.otf",
        "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Bold.ttf"
        if bold
        else "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Regular.ttf",
    )
    for candidate in candidates:
        if Path(candidate).exists():
            return ImageFont.truetype(candidate, size)
    return ImageFont.load_default()


def _render_png(name: str, size: int):
    from PIL import Image

    out = PREVIEW_DIR / f".{name}-{size}.png"
    subprocess.run(
        ["rsvg-convert", "-w", str(size), "-h", str(size),
         str(PACK_DIR / f"{name}.svg"), "-o", str(out)],
        check=True,
    )
    image = Image.open(out).convert("RGBA")
    out.unlink(missing_ok=True)
    return image


def _wallpaper(width: int, height: int):
    from PIL import Image, ImageDraw, ImageFilter

    image = Image.new("RGB", (width, height), "#0B1330")
    pixels = image.load()
    for y in range(height):
        t = y / max(1, height - 1)
        r = int(10 + 26 * t)
        g = int(20 + 12 * t)
        b = int(48 + 34 * t)
        for x in range(width):
            pixels[x, y] = (r, g, b)

    glow = Image.new("RGB", (width, height), "#000000")
    draw = ImageDraw.Draw(glow)
    draw.ellipse((-260, 250, 620, 1130), fill="#0A7DFF")
    draw.ellipse((width - 720, -180, width + 240, 720), fill="#6D3BFF")
    draw.ellipse((width * 0.45, height * 0.45, width + 380, height + 430), fill="#E0357B")
    draw.ellipse((width * 0.75, height * 0.25, width + 240, height * 0.9), fill="#FF8A00")
    draw.ellipse((-120, height * 0.55, 500, height + 220), fill="#0ED8C2")
    glow = glow.filter(ImageFilter.GaussianBlur(170))
    return Image.blend(image, glow, 0.78)


def build_dock_preview() -> None:
    from PIL import Image, ImageDraw, ImageFilter

    width, height = 1600, 900
    background = _wallpaper(width, height).convert("RGBA")
    draw = ImageDraw.Draw(background, "RGBA")

    draw.text((56, 44), "WAYDOCK", font=_font(25, True), fill=(255, 255, 255, 220))
    draw.text((56, 82), "macOS-style functional icons", font=_font(20),
              fill=(255, 255, 255, 135))
    time_text = "12:15"
    font = _font(28, True)
    box = draw.textbbox((0, 0), time_text, font=font)
    draw.text((width - 58 - (box[2] - box[0]), 42), time_text, font=font,
              fill=(255, 255, 255, 225))

    icon_size, spacing, padding = 96, 16, 28
    n = len(PREVIEW_ORDER)
    separator_extra = 18
    separator_at = 4  # between the tool entries and Settings/Trash
    dock_width = n * icon_size + (n - 1) * spacing + padding * 2 + separator_extra
    dock_height = icon_size + padding * 2
    dock_x = (width - dock_width) // 2
    dock_y = height - dock_height - 28
    radius = 34

    # Frosted glass: blur the wallpaper under the dock and tint it.
    blurred = background.filter(ImageFilter.GaussianBlur(28))
    mask = Image.new("L", (dock_width, dock_height), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, dock_width, dock_height), radius, fill=255)
    glass = blurred.crop((dock_x, dock_y, dock_x + dock_width, dock_y + dock_height))
    tint = Image.new("RGBA", glass.size, (255, 255, 255, 30))
    glass = Image.alpha_composite(glass, tint)
    background.paste(glass, (dock_x, dock_y), mask)

    # Soft shadow under the dock.
    shadow = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle(
        (dock_x, dock_y + 16, dock_x + dock_width, dock_y + dock_height + 18),
        radius, fill=(0, 0, 0, 140),
    )
    shadow = shadow.filter(ImageFilter.GaussianBlur(20))
    background = Image.alpha_composite(background, shadow)

    # Border around the dock.
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    ImageDraw.Draw(overlay).rounded_rectangle(
        (dock_x, dock_y, dock_x + dock_width, dock_y + dock_height),
        radius, outline=(255, 255, 255, 85), width=2,
    )
    background = Image.alpha_composite(background, overlay)
    draw = ImageDraw.Draw(background, "RGBA")

    x = dock_x + padding
    running = {"org.xfce.thunar", "kitty"}
    for index, name in enumerate(PREVIEW_ORDER):
        if index == separator_at:
            x += separator_extra
            sep_x = x - separator_extra // 2
            draw.line((sep_x, dock_y + 28, sep_x, dock_y + dock_height - 28),
                      fill=(255, 255, 255, 62), width=2)
        icon = _render_png(name, icon_size)
        background.alpha_composite(icon, (x, dock_y + padding))
        if name in running:
            dot_x = x + icon_size // 2
            dot_y = dock_y + dock_height - 10
            draw.ellipse((dot_x - 4, dot_y - 4, dot_x + 4, dot_y + 4),
                         fill=(255, 255, 255, 205))
        x += icon_size
        if index < n - 1:
            x += spacing

    PREVIEW_DIR.mkdir(parents=True, exist_ok=True)
    background.convert("RGB").save(PREVIEW_DIR / "dock-preview.webp", "WEBP",
                                   quality=92, method=6)


def build_sheet_preview() -> None:
    from PIL import Image, ImageDraw

    width, height = 1600, 920
    image = Image.new("RGBA", (width, height), "#0B1120")
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, width, 196), fill=(20, 32, 64, 255))
    draw.rectangle((0, 196, width, height), fill=(10, 16, 30, 255))
    draw.text((70, 48), "macOS-style functional icons", font=_font(44, True),
              fill=(255, 255, 255))
    draw.text((72, 114), "Waydock · 6 functional SVG icons + 10 aliases · 1024 × 1024",
              font=_font(23), fill=(196, 210, 235))

    cell_w, cell_h = 480, 330
    left, top = 60, 226
    labels = {
        "fuzzel": "fuzzel · launcher",
        "org.gnome.Nautilus": "org.gnome.Nautilus · files",
        "org.xfce.thunar": "org.xfce.thunar · files",
        "kitty": "kitty · terminal",
        "org.gnome.Settings": "org.gnome.Settings · settings",
        "user-trash": "user-trash · trash",
    }
    for i, name in enumerate(PREVIEW_ORDER):
        row, col = divmod(i, 3)
        x = left + col * cell_w
        y = top + row * cell_h
        draw.rounded_rectangle(
            (x + 10, y + 4, x + cell_w - 10, y + cell_h - 14),
            radius=28, fill=(20, 28, 49), outline=(41, 53, 80), width=1,
        )
        icon = _render_png(name, 212)
        image.alpha_composite(icon, (x + (cell_w - 212) // 2, y + 22))
        label = labels[name]
        font = _font(21, True)
        bbox = draw.textbbox((0, 0), label, font=font)
        draw.text((x + (cell_w - (bbox[2] - bbox[0])) // 2, y + 248), label,
                  font=font, fill=(206, 218, 240))

    image.convert("RGB").save(PREVIEW_DIR / "icon-sheet.webp", "WEBP",
                              quality=92, method=6)


def generate_previews() -> None:
    if not shutil.which("rsvg-convert"):
        print("rsvg-convert not found; skipping preview generation", file=sys.stderr)
        return
    try:
        import PIL  # noqa: F401
    except ImportError:
        print("Pillow not installed; skipping preview generation", file=sys.stderr)
        return
    build_dock_preview()
    build_sheet_preview()
    print(f"Wrote previews to {PREVIEW_DIR}")


def main() -> None:
    generate_icons()
    if "--no-preview" not in sys.argv:
        generate_previews()


if __name__ == "__main__":
    main()
