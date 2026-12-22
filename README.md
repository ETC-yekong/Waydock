# Waydock

**当前版本：0.0.8-dev**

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
- ✅ **现代化设置界面**：侧边栏 + 分组卡片的 macOS / KDE 风格界面，支持实时预览、草稿与应用
- ✅ **关于页**：在设置中查看版本、作者、许可证与 GitHub 仓库链接，并可一键在浏览器中打开
- ✅ **品牌 Logo**：Wave + Dock 矢量标识，应用于设置侧边栏与关于页
- ✅ **导入图标**：支持自定义 PNG / SVG 图标路径
- ✅ **自由排序 / 分区**：在 dock 上拖动图标或分隔线调整顺序与分区；右键分隔线/图标/空白处可直接增删分隔线
- ✅ **Dock 小组件**：内置时钟、日期、CPU、内存、磁盘、网络速率、系统运行时间、电池、回收站共 9 个组件
- ✅ **自定义应用图标**：可为指定应用设置自定义图标（图片路径或图标包内图标名）

## 依赖

构建依赖（Arch 包名）：

- `gcc` / `cmake` / `ninja`
- `wayland`（libwayland-client）
- `wayland-protocols`（提供 wayland-scanner）
- `cairo`
- `glib2`
- `librsvg`
- `libxkbcommon`
- `fontconfig`

```bash
sudo pacman -S --needed gcc cmake ninja wayland wayland-protocols cairo glib2 \
    librsvg libxkbcommon fontconfig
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

## 二进制包

`packaging/` 目录提供打包脚本。安装包只提供终端命令 `waydock`，不包含桌面快捷方式或 `.desktop` 文件。

- **Linux 通用二进制包**（x86_64）：运行 `./packaging/build-linux.sh`，生成
  `dist/waydock-<version>-linux-x86_64.tar.gz`。解压后可直接运行 `./waydock`，
  或按包内 `INSTALL.md` 安装到系统。
- **Arch Linux 包**：运行 `./packaging/build-arch.sh`，生成
  `dist/waydock-<pkgver>-1-x86_64.pkg.tar.zst`，使用
  `sudo pacman -U dist/waydock-*.pkg.tar.zst` 安装。

打包需要 `gcc`、`pkg-config`、`wayland`（含 `wayland-scanner`）和运行依赖库；
Arch 包还需要 `makepkg`。Arch 打包脚本从当前已提交的源码（`HEAD`）构建，
不会把本地的配置改动打进包里。

## 配置

配置文件搜索顺序：

1. `$XDG_CONFIG_HOME/waydock/waydock.conf`
2. `~/.config/waydock/waydock.conf`
3. `/etc/waydock/waydock.conf`

参考 [`config/waydock.conf`](config/waydock.conf) 了解全部选项。

### Dock 布局、分区与组件

Dock 中显示的条目由 `[layout]` 段按顺序定义：

```ini
[layout]
entry = launcher|终端|utilities-terminal|kitty
entry = widget|clock
entry = widget|cpu
entry = divider
entry = app|firefox
entry = app|org.gnome.Nautilus
entry = widget|disk
entry = widget|net
entry = widget|trash
```

条目格式：

- `app|<desktop id>`：固定应用（旧版 `[pinned]` 会在加载时自动迁移到这里）
- `launcher|<名称>|<图标>|<命令>`：自定义启动项（旧版 `[launchers]` 自动迁移）
- `widget|<类型>`：内置组件，类型支持 `clock`（时钟）、`date`（日期）、`cpu`、`mem`（内存）、`disk`（磁盘）、`net`（网络速率）、`uptime`（运行时间）、`battery`（电池）、`trash`（回收站）。回收站使用 macOS 风格的垃圾桶图标：空桶与有文件时的状态不同，左键点击或右键菜单可打开系统回收站
- `divider`：分区之间的分隔线

没有写入 `[layout]` 的运行中应用会动态追加到末尾。可在 dock 上直接拖动图标/分隔线调整顺序和分区；右键分隔线可删除它，右键图标可在左侧/右侧添加分隔线，右键 dock 空白处可在末尾添加分隔线。设置窗口的「组件」页也提供添加/删除入口。

### 自定义应用图标

在 `[icons]` 段用 `override` 为指定应用覆盖图标（值为图片路径或图标包内的图标名）：

```ini
[icons]
override = kitty|/home/you/Pictures/kitty.svg
override = firefox|my-firefox-icon
```

也可以在设置窗口的「图标」页填写应用 ID 并选择图片文件（PNG / SVG / XPM）。图标查找顺序：自定义覆盖 → 图标包 → 系统图标主题。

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
