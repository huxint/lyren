# 构建、配置与开发

本文说明 Lyren 的编译依赖、构建选项、运行时配置路径、命令行控制与开发诊断工具。

## 环境与依赖

本项目面向 Arch Linux 桌面环境，运行需提供 Wayland 会话、Vulkan 驱动与 PipeWire 服务。所有运行时库、Vulkan 头文件、Wayland 协议定义与测试框架均直接使用宿主系统包；仅少数版本敏感的纯头文件库 (`glaze`、`nanosvg`、`nexus`) 固定于 [cmake/Deps.cmake](../cmake/Deps.cmake) 并缓存到 `.cache/deps`。

| 分类 | 依赖项 |
|---|---|
| **构建工具与协议 / 头文件** | 支持 C++26 的 GCC 16、CMake 4.0+、Ninja、`shaderc` (`glslc`)、`vulkan-headers`、`wayland-protocols`、`doctest` (测试用) |
| **系统运行时库** | `curl`、`flac`、`fontconfig`、`freetype2`、`giflib`、`harfbuzz`、`libfdk-aac`、`libjpeg-turbo`、`libogg`、`libpipewire`、`libpng`、`libvorbis`、`libwebp`、`libxkbcommon`、`mpg123`、`openssl`、`opus`、`qrencode`、`sqlite`、`systemd-libs`、`taglib`、`vulkan-icd-loader`、`wayland`、`zlib` |

在 Arch Linux 上可一次性安装所需构建与运行时依赖:

```sh
sudo pacman -S --needed base-devel cmake ninja shaderc vulkan-headers wayland-protocols doctest \
  curl flac fontconfig freetype2 giflib harfbuzz libfdk-aac libjpeg-turbo libogg libpipewire \
  libpng libvorbis libwebp libxkbcommon mpg123 openssl opus qrencode sqlite systemd-libs \
  taglib vulkan-icd-loader wayland zlib
```

## 构建与测试

NixOS 和 Home Manager 用户也可通过项目 flake 安装，见 [NixOS 与 Home Manager 安装](nixos.md)。

使用预设直接配置并编译 (`FetchContent` 头文件缓存写入 `.cache/deps`，供所有预设共享):

```sh
cmake --preset default
cmake --build --preset default
./build/lyren
```

执行已启用的测试套:

```sh
ctest --preset default
```

[CMakePresets.json](../CMakePresets.json) 内置了 `default` (`RelWithDebInfo`)、`release`、`asan` (AddressSanitizer / UBSan) 与 `tsan` (ThreadSanitizer) 预设，全部共享 `.cache/deps`:

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
```

### CMake 可选参数

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-DBUILD_TESTING=OFF` | `ON` | 仅构建 `lyren` 主程序与 `lyren-probe` 命令行工具 |
| `-DLYREN_LTO=OFF` | `ON` | 关闭 Release / RelWithDebInfo 的链接时优化 (LTO) |
| `-DLYREN_NATIVE=ON` | `OFF` | 按本机 CPU 优化 (`-march=native`)；产物需兼容架构运行 |
| `-DLYREN_WERROR=ON` | `OFF` | 将项目编译告警视为错误 (`-Werror`，CI 默认开启) |
| `-DLYREN_TEST_GRAPHICS=ON` | `OFF` | 启用 Wayland / Vulkan 图形集成测试 (需 `kwin_wayland`) |

## 配置与数据

Lyren 遵循 XDG Base Directory 规范，首次启动自动生成默认配置文件，完整配置项见 [assets/default-config.toml](../assets/default-config.toml)。

| 路径 | 用途 |
|---|---|
| `~/.config/lyren/config.toml` | 主配置文件 (遵循 `XDG_CONFIG_HOME`，除 GPU 选择外即时生效) |
| `~/.config/lyren/themes/*.toml` | 用户自定义主题配色目录 |
| `~/.local/state/lyren/state.json` | 播放队列、进度与界面持久化状态 (遵循 `XDG_STATE_HOME`) |
| `~/.local/state/lyren/lyren.db` | SQLite 增量数据库 (搜索历史、听歌统计、离线缓存固定、本地歌单、本地文件元数据缓存与歌词偏移/候选绑定) |
| `~/.local/state/lyren/credentials` | `systemd` 用户凭据加密保存的各平台账号会话 |

### 命令行选项

单实例运行模式下，重复启动会唤起已有窗口；也可通过命令行控制运行中实例或打开链接与本地文件:

```sh
lyren [--toggle | --next | --prev | --lyrics | --open URL|PATH | --purge] [--debug] [--script FILE] [URL|PATH...]
```

### 默认快捷键

可在 `config.toml` 的 `[shortcuts]` 段或设置页中自定义或解除绑定:

| 操作 | 默认快捷键 | 操作 | 默认快捷键 |
|---|---|---|---|
| 播放 / 暂停 | `Space` | 打开正在播放舞台 | `L` |
| 快退 / 快进 | `Left` / `Right` | 全屏切换 | `F11` |
| 上一首 / 下一首 | `Ctrl+Left` / `Ctrl+Right` | 播放队列面板 | `Q` |
| 音量增 / 减 | `Up` / `Down` | 评论面板 | `C` |
| 静音切换 | `M` | 桌面歌词开关 | `D` |
| 聚焦搜索栏 | `/` | 退出应用 | `Ctrl+Q` |
| 快捷键面板 | `?` | | |

点选曲目后，方向键 `↑` / `↓` 改为移动选中行。`Home` / `End` 跳到首尾，`Page Up` / `Page Down` 按页移动。按住 `Shift` 移动可扩展或收缩选区，`Ctrl+A` 选择当前筛选结果，`Enter` 播放所选歌曲。在列表筛选框中按 `↓` 或 `Enter` 可将焦点移到第一条匹配结果。

可滚动的对话框也支持 `Page Up` / `Page Down` 翻页和 `Home` / `End` 跳到首尾。编辑文字或录制快捷键时，按键优先交给当前控件。

## 开发与诊断

- `./build/lyren --debug` 启用调试日志。
- `--script FILE` 支持重放应用内输入并截图，建议使用独立 D-Bus 会话与隔离 XDG 目录:

```sh
dbus-run-session -- env \
  XDG_CONFIG_HOME="$PWD/.scratch/config" \
  XDG_STATE_HOME="$PWD/.scratch/state" \
  XDG_CACHE_HOME="$PWD/.scratch/cache" \
  ./build/lyren --script .scratch/session.txt
```

- `./build/lyren-probe` 提供平台接口诊断、账号连通性检查 (`qishui check`) 与音频播放检查，命令及参数见 [tools/lyren-probe.cpp](../tools/lyren-probe.cpp)。
- 启用提交前自动格式化 (使用 `clang-format` 与 Python 3，按 [.clang-format](../.clang-format) 格式化暂存的 C/C++ 文件):

```sh
git config core.hooksPath .githooks
```

## 目录结构

| 目录 | 构建目标 | 职责 |
|---|---|---|
| [src/core/](../src/core/) | `lyren_core` | 事件循环、C++26 协程调度、加密、编码转换、国际化与基础类型 |
| [src/net/](../src/net/) | `lyren_media` | 基于 `libcurl` 的异步 HTTP 请求与渐进式下载 |
| [src/audio/](../src/audio/) | `lyren_media` | 环形缓冲、6 种原生解码器、10 段 EQ、变调倍速与 PipeWire 输出 |
| [src/media/](../src/media/) | `lyren_media` | 统一音乐数据模型、`Provider` 平台契约与多格式歌词解析 |
| [src/ncm/](../src/ncm/) [src/qq/](../src/qq/) [src/qishui/](../src/qishui/) [src/kugou/](../src/kugou/) [src/bodian/](../src/bodian/) [src/subsonic/](../src/subsonic/) | `lyren_providers` | 网易云、QQ、汽水、酷狗、波点与 OpenSubsonic 平台适配器 |
| [src/wl/](../src/wl/) | `lyren_ui` | Wayland 客户端窗口、指针 / 键盘 / 输入法与 `wlr-layer-shell` 表面 |
| [src/gfx/](../src/gfx/) | `lyren_ui` | Vulkan 渲染上下文、自研着色器管线与多格式图像解码 |
| [src/text/](../src/text/) | `lyren_ui` | Fontconfig 字体管理、HarfBuzz 整形、字形图集与 `nanosvg` 图标栅格化 |
| [src/ui/](../src/ui/) | `lyren_ui` | 即时模式组件、明暗主题系统、动效曲线与快捷键管理 |
| [src/sys/](../src/sys/) | `lyren_core` / `lyren_model` | TOML 配置、`systemd` 加密凭据 (`lyren_core`) 与 MPRIS、`lyren.Lyrics`、托盘、全局快捷键 (`lyren_model`) |
| [contrib/gnome-shell/](../contrib/gnome-shell/) | — | GNOME Shell 45 – 50 桌面歌词扩展 (消费 `lyren.Lyrics` 与 MPRIS) |
| [src/local/](../src/local/) | `lyren_model` | 本地音乐库扫描、`TagLib` 标签提取与 `inotify` 目录监听 |
| [src/app/](../src/app/) | `lyren_lib` | 应用装配、图片工作池缓存、脚本回放与状态持久化 |
| [src/app/model/](../src/app/model/) | `lyren_model` | 播放、跨平台匹配、本地歌单、离线固定、曲库、评论与社交状态机 |
| [src/app/view/](../src/app/view/) | `lyren_lib` | 窗口外壳、页面、播放栏、正在播放舞台、歌词卡片、设置与桌面歌词 |
