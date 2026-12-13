# Waydock

**当前版本：0.0.1.2 (dev)**

Waydock 是一个**原生 Wayland 停靠栏（Dock）**，轻量、简洁、可自定义。

它使用 C 编写，通过 `wlr-layer-shell` 协议停靠在屏幕边缘，用 Cairo 做软件渲染（shm），无需 GPU 加速即可工作。参考了 [waybar](https://github.com/Alexays/Waybar) 的架构思路，但 waydock 专注于做 Dock（应用启动器 + 任务栏），而不是状态栏。

## 特性

- ✅ **原生 Wayland**：直接使用 `wlr-layer-shell` 协议，无 X11 依赖
- ✅ **轻量**：单二进制，软件渲染，无 GPU 依赖，内存占用小
- ✅ **应用启动器**：固定（pin）应用，点击启动
- ✅ **任务栏**：通过 `foreign-toplevel` 协议显示运行中的窗口并支持点击激活
- ✅ **多窗口选择**：同一应用打开多个窗口时，点击图标弹出窗口列表供选择（当前窗口有圆点标记）
- ✅ **窗口数角标**：图标右下角显示打开的窗口数量（1=圆点，2/3/4+=数字）
- ✅ **图标主题**：遵循 freedesktop 图标主题规范，支持 symbolic / full 图标
- ✅ **可自定义**：通过配置文件完全控制位置、尺寸、颜色、图标等
- ✅ **导入图标**：支持自定义 PNG / SVG 图标路径

## 依赖

构建依赖（Arch 包名）：

- `gcc` / `cmake` / `ninja`
- `wayland`（libwayland-client）
- `wayland-protocols`（提供 wayland-scanner）
- `cairo`
- `glib2`
- `librsvg`

```bash
sudo pacman -S --needed gcc cmake ninja wayland wayland-protocols cairo glib2 librsvg
```

## 构建

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
sudo cmake --install build   # 安装到 /usr/local/bin
```

## 运行

```bash
waydock                # 使用默认配置
waydock -c /path/to/waydock.conf   # 指定配置
```

## 配置

配置文件搜索顺序：

1. `$XDG_CONFIG_HOME/waydock/waydock.conf`
2. `~/.config/waydock/waydock.conf`
3. `/etc/waydock/waydock.conf`

参考 [`config/waydock.conf`](config/waydock.conf) 了解全部选项。

### 固定应用

`[pinned]` 段列出固定到 dock 的应用。值可以是：

- `.desktop` 文件 id（不含 `.desktop` 后缀），如 `firefox`、`org.gnome.Nautilus`
- 绝对路径，如 `/usr/share/applications/kitty.desktop`

```ini
[pinned]
app = firefox
app = org.gnome.Nautilus
app = kitty
```

### 导入自定义图标

方式一：把 PNG/SVG 放到 `~/.local/share/icons/<主题>/` 下，遵循 freedesktop 图标主题结构。

方式二：在 `.desktop` 文件的 `Icon=` 字段直接写绝对路径，例如：

```ini
Icon=/home/you/Pictures/my-icon.svg
```

Waydock 会直接加载该路径（支持 PNG 和 SVG，自动缩放到 `icon-size`）。

## 支持的合成器

Waydock 使用 `wlr-layer-shell` 协议，支持所有实现该协议的合成器，包括：

- **niri**（推荐，已在 niri 26.04 上验证）
- sway / swayfx
- Hyprland
- wayfire
- river
- KDE Plasma（KWin）

## 工作原理

```
┌─────────────────────────────────────────┐
│ main.c   事件循环 + 输入处理            │
├─────────────────────────────────────────┤
│ wayland.c  display/registry/seat/output │
│ dock.c     layer-surface + Cairo 渲染   │
│ app.c      .desktop 解析 + 启动         │
│ icon.c     图标主题查找 + SVG/PNG 加载  │
│ toplevel.c foreign-toplevel 任务栏      │
│ config.c   配置文件解析                 │
└─────────────────────────────────────────┘
```

## 许可

MIT
