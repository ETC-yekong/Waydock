# Waydock Linux 二进制包

本包只安装终端命令，不创建桌面快捷方式或 `.desktop` 文件。Waydock 需要通过终端启动。

## 直接运行

解压后在终端进入目录，执行：

```bash
./waydock
```

或指定配置文件：

```bash
./waydock -c ./waydock.conf
```

## 安装到系统（可选）

```bash
sudo install -Dm755 waydock /usr/local/bin/waydock
sudo install -Dm644 waydock.conf /etc/waydock/waydock.conf
```

之后在终端直接执行 `waydock` 即可。

## 运行依赖

Wayland 会话以及以下运行库：

- `wayland-client`
- `cairo`
- `glib2`
- `librsvg`
- `libxkbcommon`
- `fontconfig`

各发行版的包名可能不同。例如 Debian / Ubuntu 通常需要
`libwayland-client0`、`libcairo2`、`libglib2.0-0`、`librsvg2-2`、
`libxkbcommon0`、`libfontconfig1`。

配置文件搜索顺序为 `$XDG_CONFIG_HOME/waydock/waydock.conf`、
`~/.config/waydock/waydock.conf`、`/etc/waydock/waydock.conf`。
