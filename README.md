<p align="center">
  <img src="docs/logo.png" width="120" alt="Waydock Logo">
</p>

<h1 align="center">Waydock</h1>

<p align="center">轻量、可自定义的原生 Wayland 停靠栏</p>

<p align="center">
  <strong>当前版本：0.2.0</strong> · <a href="https://github.com/ETC-yekong/Waydock/blob/main/CHANGELOG.md">更新日志</a> · <a href="https://github.com/ETC-yekong/Waydock">GitHub 仓库</a>
</p>

---

Waydock 是一个用 C 编写的原生 Wayland Dock，通过 `wlr-layer-shell` 停靠在屏幕边缘，使用 Cairo 进行软件渲染（`wl_shm`），不需要 GPU 加速。

它专注于 Dock 本身：应用启动、运行中窗口、桌面组件和分区布局；架构思路参考了 [waybar](https://github.com/Alexays/Waybar)，UI 采用简洁的 macOS / KDE 风格。

> Waydock 是终端程序，**不创建桌面快捷方式，也不包含 `.desktop` 文件**。安装后直接在终端执行 `waydock` 即可，推荐通过脚本或系统包管理器安装。

## 截图

<p align="center">
  <img src="docs/screenshot-settings.png" width="640" alt="Waydock 设置界面">
</p>

<p align="center">
  <img src="docs/screenshot-dock.png" width="720" alt="Waydock Dock 与内置组件">
</p>

## 特性

### Dock 与窗口

- 固定应用、自定义启动项与运行中应用
- 所有启动项默认使用内置启动器图标；如需自定义，可在配置中填写图片路径
- 通过 `foreign-toplevel` 协议显示运行中的窗口并支持点击激活
- 同一应用有多个窗口时，点击图标弹出窗口预览卡片（应用图标、窗口标题、当前窗口标记）
- 窗口数量角标（1 个为圆点，2/3/4+ 为数字）
- 右键应用可启动、关闭所有窗口、固定/取消固定、设置或退出
- 兼容 Flatpak 应用与 Flatpak 软件商店的桌面条目和图标
- 原生 Wayland 应用，不通过 XWayland 运行；仅支持 Wayland 会话

### 布局、分区与组件

- **编辑 Dock**：右键 Dock 空白处开启编辑模式，图标轻微晃动并显示红色移除按钮，点击即可移除
- 拖动图标时显示目标位置与悬浮图标，松手完成排序；拖到边缘不会误删，移出仍可通过编辑模式或右键菜单完成
- 悬停图标显示应用 / 启动项 / 组件名称（水平 Dock）
- 直接在 Dock 上拖动图标调整顺序，拖动分隔线调整分区
- 右键分隔线可删除；右键图标/启动器/组件可在左侧或右侧添加分隔线
- 右键组件、启动器可「从 Dock 移除」
- 右键 Dock 空白处可在末尾添加分隔线、打开设置或退出；「添加小组件…」直接打开设置的组件页
- 小组件合并为 5 个：时间日期、系统监视、回收站、下载文件夹、设置
- 组件不再局限于软件图标的正方形尺寸：时间日期为 2 倍图标宽，系统监视为 3 倍图标宽（竖向 Dock 时自动转为竖长条）
- 点击小组件查看详情：系统监视打开性能面板，时间日期显示当前时间，回收站与下载文件夹列出内容，设置组件直接打开设置
- 默认在 Dock 最右侧加入「设置」组件，可在组件设置中添加、移除或重新排序
- 回收站组件使用 macOS 风格的垃圾桶图标：空桶/满桶状态自动切换，点击查看内容，右键菜单可打开系统回收站

| 组件类型 | 显示内容 |
|---|---|
| `datetime` | 长条组件（2× 图标宽）：星期/月/日 + 时间 |
| `sysmon` | 长条组件（3× 图标宽）：CPU、内存、磁盘、网络、运行时间、电池同时显示 |
| `trash` | 回收站，空桶/满桶两种状态，点击列出回收站内容 |
| `downloads` | 下载文件夹，显示项目数量，点击列出文件内容 |
| `settings` | Waydock 设置入口，默认放在最右侧 |

旧配置中的 `clock` / `date` 会自动合并为 `datetime`，`cpu` / `mem` / `disk` / `net` / `uptime` / `battery` 会自动合并为 `sysmon`，并去除重复项。

### 外观

- 背景效果：纯色、亚克力、毛玻璃、液态玻璃
- 图标主题（freedesktop 主题规范，支持 symbolic / full）、自定义图标包
- 为单个应用覆盖自定义图标（图片路径或图标包内图标名）
- 图标动画（悬停放大、启动跳动）、可调圆角、尺寸与边距
- 品牌 Logo 与 KDE / macOS 系统设置风格的设置界面，支持自定义主题色

### 设置界面

右键 Dock 项目或空白处选择「设置」打开，也可以点击 Dock 最右侧的「设置」小组件。设置支持草稿模式、实时预览、应用后保存，未应用退出会自动还原；配置文件相关操作（打开位置、导入、导出）位于「常规」页底部。

设置界面是普通的 Wayland 窗口（`xdg-shell`），可被窗口管理器管理、默认以浮动窗口打开并支持拖动/聚焦；界面参考 KDE 系统设置与 macOS 系统设置，简洁分组并提供左侧搜索框。支持自定义主题色（8 个预设色板或输入 `#RRGGBB`）、小组件实时预览、多窗口预览卡片、图标包切回默认以及配置导入导出。

设置页签已精简为 7 个：`常规` · `行为` · `外观` · `组件` · `图标` · `启动器` · `关于`。

搜索框支持输入关键词（如 `icon`、`widget`、`主题色`、`更新`、`config`），回车打开第一个结果，点击结果跳转到对应设置页。关于页会显示版本、作者、许可证、GitHub 仓库，以及 GitHub Release 更新状态，发现新版本时可以一键打开下载页。

## 运行要求

- Wayland 桌面会话
- 合成器需要实现：
  - `wlr-layer-shell-unstable-v1`（必需）
  - `wlr-foreign-toplevel-management-unstable-v1`（显示运行中窗口/任务栏功能）
- 当前在 **niri 26.04** 上完成验证；其他实现上述协议的合成器也可尝试
- 不支持 `wlr-layer-shell` 的合成器（例如 KDE Plasma 的 KWin）无法运行

运行时依赖（Arch 包名）：

`wayland` `cairo` `glib2` `librsvg` `libxkbcommon` `fontconfig`

## 安装与运行

### Arch Linux 包

在仓库根目录运行：

```bash
./packaging/build-arch.sh
sudo pacman -U dist/waydock-*.pkg.tar.zst
```

安装后在终端直接运行：

```bash
waydock
```

包会安装：

- `/usr/bin/waydock`
- `/etc/waydock/waydock.conf`（默认配置）
- `/usr/share/doc/waydock/`（README、INSTALL、LICENSE）

程序版本为 `0.1.1-dev`。

### Linux 通用二进制包（x86_64）

```bash
./packaging/build-linux.sh
tar -xzf dist/waydock-*-linux-x86_64.tar.gz
cd waydock-*-linux-x86_64
./waydock
```

也可以安装到系统：

```bash
sudo install -Dm755 waydock /usr/local/bin/waydock
sudo install -Dm644 waydock.conf /etc/waydock/waydock.conf
waydock
```

通用包内包含默认配置、README、LICENSE 和 `INSTALL.md`，按 `INSTALL.md` 说明安装运行依赖即可。两种安装包都不包含 `.desktop` 文件。

### 从源码构建

Arch 构建依赖：

```bash
sudo pacman -S --needed base-devel cmake ninja wayland cairo glib2 librsvg \
    libxkbcommon fontconfig
```

使用 CMake 构建：

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/waydock -v
```

也可以使用 `./packaging/build-linux.sh` 或 `./packaging/build-arch.sh` 直接构建并生成安装包。

命令行参数：

```bash
waydock                      # 启动（自动搜索配置文件）
waydock -c /path/to/file     # 指定配置文件
waydock -v                   # 显示版本
waydock -h                   # 显示帮助
```

## 配置

配置文件按以下顺序查找，使用第一个存在的文件：

1. `$XDG_CONFIG_HOME/waydock/waydock.conf`
2. `~/.config/waydock/waydock.conf`
3. `/etc/waydock/waydock.conf`

完整的配置项说明和注释示例见 [`docs/waydock.conf.example`](docs/waydock.conf.example)。

### Dock 布局

Dock 显示的条目由 `[layout]` 段按顺序定义：

```ini
[layout]
entry = launcher|终端||kitty
entry = widget|datetime
entry = widget|sysmon
entry = divider
entry = app|firefox
entry = widget|trash
```

条目格式：

| 格式 | 说明 |
|---|---|
| `app|<id>` | 固定应用；`id` 可以是 `.desktop` 文件 ID、`.desktop` 路径或应用 ID |
| `launcher|<名称>|<图标>|<命令>` | 自定义启动项；`图标` 留空或非图片路径时使用内置启动器图标，填写图片路径可覆盖 |
| `widget|<类型>` | 内置小组件，类型见上表 |
| `divider` | 分隔线 |

未写入 `[layout]` 的运行中应用会在 `show-running = true` 时自动追加到末尾，也可以在右键菜单中固定。旧版的 `[pinned]` / `[launchers]` 段会在加载时自动迁移到 `[layout]`。

### 自定义应用图标

在 `[icons]` 段用 `override` 覆盖指定应用的图标：

```ini
[icons]
override = firefox|/home/you/Pictures/firefox.svg
override = kitty|kitty
```

也可以使用设置窗口的「图标」页，通过文件浏览器选择 PNG / SVG / XPM 图片。图标查找顺序为：自定义覆盖 → 自定义图标包 → 系统图标主题。

### 配置说明

- 颜色格式为 `RRGGBB` 或 `RRGGBBAA` 十六进制值
- `effect` 可选 `none`（或 `solid`）、`acrylic`、`frosted`、`liquid`
- `border-color` / `border-width` 为旧版配置键，仍可读取但边框已不再绘制
- 设置窗口的修改先保存在草稿中，点击「应用」后才会写入当前配置文件

## 项目结构

```text
src/
  main.c        事件循环、命令行参数与输入分发
  wayland.c     Wayland registry / 输出 / 输入设备
  dock.c        Dock surface、布局、渲染、组件与交互
  menu.c        窗口选择菜单、右键菜单与小组件详情弹窗
  details.c     系统监视、回收站与下载文件夹详情内容
  settings.c    设置窗口（草稿、预览、常规/行为/外观/组件/图标/启动器/关于）
  logo.c        Wave + Dock 矢量 Logo
  update.c      GitHub Release 更新检测与版本比较
  app.c         .desktop 解析与应用启动
  icon.c        图标主题 / 图标包 / PNG / SVG 加载
  toplevel.c    foreign-toplevel 窗口管理
  text.c        Cairo 文本渲染
  config.c      配置解析、迁移与保存
protocols/      wlr-layer-shell 等 Wayland 协议 XML
packaging/      Linux / Arch Linux 打包脚本、PKGBUILD 与默认配置
docs/           Logo、截图与配置示例
```

## 许可

[MIT License](LICENSE)

作者：ETC-yekong · 仓库：[https://github.com/ETC-yekong/Waydock](https://github.com/ETC-yekong/Waydock)
