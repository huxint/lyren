<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/banner-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/banner-light.svg" />
  <img src="docs/assets/banner-dark.svg" alt="Lyren (弦间)" width="760" />
</picture>

<p>
  <img src="https://img.shields.io/badge/C%2B%2B-26-18181b?style=flat-square&logo=cplusplus&logoColor=white" alt="C++26" />
  <img src="https://img.shields.io/badge/Display-Wayland-18181b?style=flat-square&logo=wayland&logoColor=white" alt="Wayland" />
  <img src="https://img.shields.io/badge/Renderer-Vulkan-18181b?style=flat-square&logo=vulkan&logoColor=white" alt="Vulkan" />
  <img src="https://img.shields.io/badge/Audio-PipeWire-18181b?style=flat-square&logo=linux&logoColor=white" alt="PipeWire" />
  <img src="https://img.shields.io/badge/Build-CMake%204.0%2B-18181b?style=flat-square&logo=cmake&logoColor=white" alt="CMake 4.0+" />
</p>

<p>
  <a href="#核心特性">核心特性</a>
  &nbsp;|&nbsp;
  <a href="#界面预览">界面预览</a>
  &nbsp;|&nbsp;
  <a href="#平台支持">平台支持</a>
  &nbsp;|&nbsp;
  <a href="#安装">安装</a>
  &nbsp;|&nbsp;
  <a href="#系统架构">系统架构</a>
  &nbsp;|&nbsp;
  <a href="#相关文档">相关文档</a>
</p>

<p>
  <strong>Lyren (弦间)</strong> 是一款面向 Wayland 桌面的 C++26 原生音乐播放器，采用自研 Vulkan 即时模式渲染与 PipeWire 音频输出，通过统一界面整合五大在线音乐平台、OpenSubsonic 自建服务器与本地音乐库。
</p>

<br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/preview-dark.webp" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/preview-light.webp" />
  <img src="docs/assets/preview-dark.webp" alt="Lyren 主界面预览" width="100%" />
</picture>

</div>

---

## 核心特性

### 多平台接入、自建服务器与本地音乐库
- 统一适配 **网易云音乐、QQ 音乐、汽水音乐、酷狗音乐、波点音乐**，支持同时接入多个 **OpenSubsonic / Subsonic** 自建音乐服务器 (Navidrome、Gonic 等)，并内置基于 `TagLib` 与 `inotify` 的 **本地音乐库** 自动扫描与增量更新。
- 推荐、搜索、资料库与账号会话按平台独立管理；界面依据平台 `Provider` 能力动态展示歌单、收藏、评论、听众主页、动态及账号入口。
- 播放队列按曲目归属自动调度对应平台资源，支持跨平台音轨自动匹配回退、单曲与歌单离线固定缓存、跨平台歌词手动切换与单曲时间轴微调、词曲制作信息查看以及多选批量歌单编辑。

### 原生音频引擎与 PipeWire 输出
- 内置 **MP3、FLAC、AAC (含非分段 MP4 CENC 解密)、Vorbis、Opus、WAV** 原生解码器，支持 HTTP Range 渐进式缓冲与任意进度跳转。
- 基于 PipeWire 直接输出，支持输出设备热切换、外部 DAC 采样率直通、10 段均衡器、变调保持倍速播放、切歌淡入淡出 / 无缝切换与 ReplayGain 响度均衡。

### Vulkan 即时模式界面与排版
- 全链路自研 Vulkan 渲染管线与即时模式布局，推荐页采用 Bento 卡片网格并支持日推、私人 FM、私人雷达与新歌新碟一键播放；采用 HarfBuzz + FreeType + Fontconfig 实现分角色字体配置 (英文、中文、数字、歌词) 与实时预览。
- 内置 6 套明暗配色 (Obsidian、Mocha、Twilight、Espresso、Paper、Ivory)，支持自定义 TOML 配色与 OKLab 封面感知取色。
- 配备输出 RMS 电平驱动且带副歌标记与一键跳转的进度琴弦、全屏沉浸播放舞台、逐字高亮 / 翻译 / 音译同步歌词，以及歌词分享卡片 PNG 导出。

### 深度 Wayland 桌面集成
- 原生 Wayland 客户端，支持 `fractional-scale` (缺失时自动回退整数缩放)、`text-input-v3`、`xdg-decoration` 及 `wlr-layer-shell` 独立桌面歌词表面 (支持浮窗 / 灵动岛、位置吸附与防误触锁定)。
- 完整集成 MPRIS 媒体控制、StatusNotifier 系统托盘 (有 `layer-shell` 时呈现自绘 Vulkan 弹窗，无 `layer-shell` 时自动暴露 `com.canonical.dbusmenu` 原生菜单)、`lyren.Lyrics` D-Bus 逐字歌词广播、XDG `GlobalShortcuts` 全局快捷键与 `systemd` 用户凭据加密保存。
- GNOME Wayland 桌面可在设置 -> 桌面歌词中一键安装、启停或卸载内置的 [GNOME Shell 桌面歌词扩展](contrib/gnome-shell/README.md)，通过 `lyren.Lyrics` 实现原生置顶悬浮歌词与顶栏歌词胶囊。

---

## 界面预览

<table>
  <tr>
    <td width="50%" align="center">
      <img src="docs/assets/preview-stage.webp" alt="正在播放舞台与逐字歌词" width="100%" />
      <br />
      <sub><strong>正在播放舞台</strong> — 封面氛围背景、逐字高亮双语歌词与进度琴弦</sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/assets/preview-settings.webp" alt="外观与主题设置" width="100%" />
      <br />
      <sub><strong>外观与排版设置</strong> — 多套内置配色实时预览、封面取色与分角色字体</sub>
    </td>
  </tr>
</table>

---

## 平台支持

界面能力随各平台适配器声明自动启用，播放地址与可用音质由对应平台响应决定。完整协议细节、能力边界与签名服务规范见 [平台接口与账号连接](docs/integrations.md)。

| 平台 | 发现与搜索 | 账号与会话 | 资料库与歌单维护 | 歌词、评论与主页 |
|---|---|---|---|---|
| **网易云音乐** | 推荐、榜单、分类 (最热 / 最新)、新歌新碟、日推、雷达推荐、多模式私人 FM、心动模式、相似歌曲、推荐排除项；全维度搜索 | 二维码登录、启动刷新、超清母带 (`jymaster`) 与 XEAPI 加密取流、凭据加密保存 | 喜欢、收藏、关注歌手、云盘 (含配额与删除)、自建歌单编辑 (名称 / 简介 / 公开) 与排序 | 逐字 / 翻译 / 音译歌词、词曲制作信息；完整评论读写、听众主页、听歌排行与动态 |
| **QQ 音乐** | 推荐、榜单、分类、新歌新碟、日推 (支持不感兴趣替换)、多模式猜你喜欢、雷达推荐、心动模式、相似歌曲、推荐排除项；全维度搜索 | QQ / 微信二维码登录、臻品母带 (`AI00`) / Hi-Res (`RS01`) 与会话自动续期、凭据加密保存 | 喜欢、收藏、关注歌手、自建歌单编辑 (名称 / 简介) 与排序 | 逐字 / 翻译歌词、词曲制作信息；完整评论读写、主页资料、关注用户与关注 / 粉丝列表 |
| **汽水音乐** | 匿名探索歌单、公开榜单、场景分类歌单、新歌榜、推荐电台、心动模式、每日歌单、相似歌曲与登录态推荐；含用户搜索 | 支持匿名公开播放；导入签名服务与会话接入个人账号 | 喜欢、收藏、关注歌手、自建歌单编辑 (名称 / 简介 / 隐私) 与排序 | 公开 / 签名取流、CENC AAC 与响度增益；逐字 / 翻译 / 音译歌词、制作团队；评论读写与用户主页 |
| **酷狗音乐** | 推荐歌单、榜单、分类歌单、新歌新碟、私人 FM、雷达推荐、心动模式、相似歌曲、推荐排除项、日推 (支持不感兴趣)；多维搜索 | 二维码登录、臻品母带 (`viper_clear`) 与设备身份 (`dfid`) 持久化保存 | 喜欢歌曲、关注歌手、收藏歌单与专辑、云盘 (含配额与删除)、最近播放、自建歌单编辑与排序 | KRC 逐字歌词与翻译、LRC、词曲制作信息；歌曲 / 专辑 / 歌单评论读写与点赞、个人主页与听歌排行 |
| **波点音乐** | 推荐模块、榜单、分类歌单、分语种新歌榜、每日推荐歌曲与歌单、为你推荐电台与雷达推荐；多维度分页搜索 | 二维码登录、Hi-Res 无损取流、`systemd` 凭据加密保存 | 喜欢、收藏、关注歌手、自建歌单编辑 (名称 / 简介 / 隐私) 与删除 | 逐行 / 逐字歌词；歌曲评论点赞、楼中楼与发表、个人及他人公开主页 |
| **OpenSubsonic** | 推荐专辑与歌单、流派分类浏览、专辑列表 (最新 / 常听 / 评分 / 随机 / A-Z)、随机电台、相似歌曲；歌曲 / 专辑 / 歌手分页搜索 | 支持同时添加多个服务器；加盐 MD5 令牌、旧版认证与 OpenSubsonic API Key，凭据加密保存 | 星标喜欢歌曲、收藏专辑、关注歌手、Scrobble 上报、自建歌单编辑 (名称 / 简介 / 隐私) 与排序 | 原生无损 / Hi-Res 或按音质服务端转码、ReplayGain 响度；OpenSubsonic 同步 / 双语歌词、`getLyrics` 回退与词曲制作信息 |
| **本地音乐库** | 文件夹自动扫描、按曲目 / 专辑 / 歌手浏览与即时筛选 | 无需账号 | `TagLib` 元数据解析、`inotify` 增量监听、本地歌单与 SQLite 索引 | 内嵌 / 同目录歌词与 ReplayGain 响度标签读取 |

> 汽水音乐无需账号即可匿名搜索和播放公开曲目；接入个人账号与签名服务的配置与诊断方法见 [汽水账号连接](docs/integrations.md#汽水账号连接)。

---

## 安装

运行需具备 **Wayland** 会话、**Vulkan** 驱动与 **PipeWire** 音频服务。

### Arch Linux (预编译包)

前往 [GitHub Releases](https://github.com/huxint/lyren/releases) 下载对应版本的 `lyren-<version>-1-x86_64.pkg.tar.zst` (可选用同页 `SHA256SUMS` 校验)，直接使用 `pacman` 安装:

```sh
sudo pacman -U lyren-<version>-1-x86_64.pkg.tar.zst
```

如需本地打包，也可以下载同页的 `PKGBUILD` 或使用仓库内的 [`packaging/arch/lyren-git/PKGBUILD`](packaging/arch/lyren-git/PKGBUILD) (构建最新 `main` 分支)，执行 `makepkg -si`。

### NixOS / Nix Flake

支持 `x86_64-linux` 与 `aarch64-linux`，可通过 Cachix 二进制缓存免编译运行:

```sh
nix run --accept-flake-config github:huxint/lyren
```

NixOS 与 Home Manager 长期安装及二进制缓存配置见 [NixOS 与 Home Manager 安装](docs/nixos.md)。

### 从源码构建

需准备 Arch Linux 下的 C++26 工具链 (GCC 16、CMake 4.0+、Ninja、`shaderc`、`vulkan-headers`、`wayland-protocols`) 及系统依赖库，完整依赖清单与构建选项见 [构建、配置与开发](docs/development.md):

```sh
git clone https://github.com/huxint/lyren.git && cd lyren
cmake --preset release -DBUILD_TESTING=OFF
cmake --build --preset release
sudo cmake --install build-release --prefix /usr/local
```

---

## 系统架构

<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/architecture-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="docs/assets/architecture-light.png" />
    <img src="docs/assets/architecture-light.png" alt="Lyren 系统架构图" width="100%" />
  </picture>
  <p><sub>可编辑 Excalidraw 源文件: <a href="docs/assets/architecture.excalidraw">docs/assets/architecture.excalidraw</a></sub></p>
</div>

---

## 相关文档

- [构建、配置与开发](docs/development.md) — 依赖清单、CMake 构建与测试、目录结构、XDG 路径及开发诊断工具
- [平台接口与账号连接](docs/integrations.md) — 五大平台与 OpenSubsonic 能力矩阵、汽水签名服务契约与歌单读写一致性约定
- [QQ 音乐接口规范](docs/qqmusic-api.md) — 请求结构、认证流程、资源标识与签名编码说明
- [资源与调度](docs/performance.md) — 缓存预算、图片工作池、线程内存布局、CENC 解码与性能测量方法
- [默认配置模板](assets/default-config.toml) — 全量配置项与默认值参考
- [测试数据说明](tests/data/README.md) — 音频 / 图像 / 加密测试夹具的生成方式与校验目标
