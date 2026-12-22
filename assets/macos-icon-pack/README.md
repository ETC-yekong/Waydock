# macOS 风格功能性图标包（Waydock 测试用）

只重绘 Dock 的**功能入口**，不重绘第三方软件图标：Edge、Lutris、VS Code、
日历、时钟等继续使用它们自己的原始图标 / 系统图标主题。

当前包含 **6 枚主图标 + 10 个兼容别名**，统一采用 macOS Big Sur / Sonoma
风格的圆角方形底板、顶部柔光、斜向高光和底部投影，画布为 **1024 × 1024**，
在 48 px 的 Dock 图标尺寸下也保持清晰。

![图标总览](../macos-icon-pack-preview/icon-sheet.webp)

![Dock 效果预览](../macos-icon-pack-preview/dock-preview.webp)

> 预览图里的 Dock 是合成的示意，实际渲染由 Waydock 使用本目录中的 SVG 完成。
> 所有图形都是原创 SVG，不含 Apple 原始素材。

## 图标对应表

| 主文件名（`Icon=` 值） | 功能 | 兼容别名 |
| --- | --- | --- |
| `fuzzel` | 启动器（九宫格） | `launcher`、`app-launcher` |
| `org.xfce.thunar` | 文件管理器（Finder 风格笑脸） | `thunar`、`file-manager` |
| `org.gnome.Nautilus` | 文件管理器（文件夹） | `nautilus`、`files` |
| `kitty` | 终端 | `terminal` |
| `org.gnome.Settings` | 设置（齿轮） | `settings` |
| `user-trash` | 废纸篓 | `trash`、`user-trash-full` |

## 在 Waydock 中使用

### 方式一：设置界面选择

打开 Waydock 设置 → **美化** → **图标包** → **选择图标包目录…**，
选择本目录后点击**应用**。

### 方式二：写入配置

在 `~/.config/waydock/waydock.conf` 的 `[icons]` 段加入（路径按实际位置修改）：

```ini
[icons]
pack = /run/media/yekong/Share/Projects/DSH-Projects/Waydock/assets/macos-icon-pack
style = full
theme-size = 48
```

当前配置里的固定应用会这样命中：

- `thunar` 的 `.desktop` 实际使用 `Icon=org.xfce.thunar` → Finder 风格笑脸
- `kitty` → 终端
- 启动器 `Fuzzel|fuzzel|fuzzel` → 九宫格启动器图标
- `microsoft-edge`、`net.lutris.Lutris` 没有放进本包，继续使用它们原有的图标
- 设置、文件文件夹（Nautilus）和废纸篓可按需额外固定或通过启动器启动

Waydock 会热重载配置文件；如果界面没有刷新，重启 Waydock 即可。
自定义图标包优先于系统图标主题，未命中的图标会继续回退到系统主题。

## 命名规则

Waydock 在图标包目录中递归按文件名查找：

1. 取应用的 `.desktop` 中 `Icon=` 的值，或窗口的 `app_id`；
2. 匹配 `<名字>.svg` / `<名字>.png` / `<名字>.xpm`；
3. 也接受 `<名字>-symbolic.svg` 这类后缀；
4. SVG 优先于 PNG。

因此新增图标时，最稳妥的方式是让文件名完全等于 `.desktop` 的 `Icon=` 值。

## 重新生成

图标由仓库里的脚本生成，修改设计后可重新运行：

```bash
python3 scripts/gen_macos_icon_pack.py
```

脚本会重写本目录的 SVG，并清理不在当前清单里的旧 SVG；同时生成
`assets/macos-icon-pack-preview/` 下的两张 WebP 预览。预览生成依赖
`rsvg-convert` 和 Python Pillow；只生成 SVG 时可加 `--no-preview`。
