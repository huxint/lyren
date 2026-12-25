# Lyren GNOME Shell 桌面歌词扩展

由于 GNOME (Mutter) 不支持 `wlr-layer-shell` 协议，桌面悬浮与顶栏歌词需要运行在 GNOME Shell 进程内。本扩展是纯呈现层：所有歌词搜索、匹配、逐字时间轴、偏移量与样式配置均由 Lyren 主程序通过 D-Bus (`lyren.Lyrics` + MPRIS) 实时同步。

## 特性

- **无感联动**: 启用后自动注册 `lyren.LyricsPresenter`，在 Lyren 播放栏点击桌面歌词按钮、按快捷键 `D` 或在设置页调整字号、配色、单双行、对齐、透明度与自动隐藏时即时生效。
- **悬浮歌词模式 (`floating`)**: 始终置顶、跨所有工作区、不进入 Dock / Alt-Tab / Overview、不抢焦点；支持逐字卡拉 OK 平滑推进、描边、翻译/音译、拖拽定位与水平居中吸附、滚轮调音量及锁定点击穿透。
- **顶栏胶囊模式 (`island`)**: 对应 Lyren 的灵动岛模式，在 GNOME 顶栏直接显示逐字高亮歌词与进度底线，滚轮调音量、中键播放/暂停、左键展开控制卡片与歌词偏移微调。
- 支持 GNOME Shell 45 – 50。

## 安装

将扩展目录软链或复制到用户扩展目录并启用:

```sh
mkdir -p ~/.local/share/gnome-shell/extensions
ln -s "$(pwd)/contrib/gnome-shell/lyren-lyrics@huxint.github.io" \
  ~/.local/share/gnome-shell/extensions/lyren-lyrics@huxint.github.io
```

在 Wayland 会话下，首次放入新扩展后需要注销重新登录让 GNOME Shell 扫描目录，然后启用:

```sh
gnome-extensions enable lyren-lyrics@huxint.github.io
```

> 若同时需要系统托盘图标与右键菜单，推荐搭配 `AppIndicator and KStatusNotifierItem Support` 扩展使用；在无 `layer-shell` 的 GNOME 环境下，Lyren 会自动通过 `com.canonical.dbusmenu` 提供原生风格托盘右键菜单。
