# Lyren Spotify Service Contract

> 本文档是 Lyren 的外部服务标准契约。Lyren 不随主仓发布 Spotify 服务实现。

> 状态: 草案
> 服务: 任意实现本契约的本地服务
> 客户端: Lyren
> 传输: HTTP/1.1 + JSON，只绑定 `127.0.0.1`
> 版本: 无路径版本前缀；`/health` 返回 `version` 字段

## 1. 目的

Lyren 不直接实现 Spotify 协议，也不随 Lyren 发布 Spotify 服务实现。Lyren 只和一个本地 headless 服务通信；这个服务由用户或第三方提供，必须实现本契约。

这份契约规定：

- Lyren 会调用哪些端点
- 请求和响应 JSON 的字段与类型
- 错误码
- 分页方式
- 能力协商
- 版本兼容规则

实现可以用任何语言。只要遵守这份契约，Lyren 就能用；不遵守，Lyren 会报 `invalid_response`，不会猜。

## 2. 通用约定

### 2.1 地址

```text
http://127.0.0.1:8787
```

服务只允许绑定 `127.0.0.1`，不要暴露到局域网。

### 2.2 鉴权

可选本地 Bearer token：

```http
Authorization: Bearer <service_token>
```

- Lyren 账号对话框里的 `service_token` 可选。
- 服务配置了 token 时，所有 `/*` 请求都必须带。
- token 只用于 Lyren 与服务之间，不是 Spotify token。
- Spotify token 只保存在服务里，绝不出现在响应中。

### 2.3 成功响应

```json
{
  "ok": true,
  "data": {}
}
```

### 2.4 错误响应

```json
{
  "ok": false,
    "error": {
    "code": "auth_required",
    "message": "Spotify session expired",
    "retry_after_ms": 0
  }
}
```

`retry_after_ms` 可选，只在 `rate_limited` 等可重试错误里出现。

### 2.5 错误码

| code | HTTP | 含义 |
|---|---:|---|
| `bad_request` | 400 | 参数缺失/非法 |
| `unauthorized` | 401 | 本地 service token 错误 |
| `auth_required` | 401 | Spotify 未登录/会话失效 |
| `forbidden` | 403 | 当前账号无权 |
| `no_audio_key` | 403 | Spotify 不给该账号 audio key |
| `not_found` | 404 | 资源不存在 |
| `not_playable` | 404 | 地区限制/无音频 |
| `conflict` | 409 | 写操作冲突 |
| `rate_limited` | 429 | Spotify 限流 |
| `unsupported` | 400 | 服务不支持该能力 |
| `upstream_error` | 502 | Spotify 上游错误 |
| `service_unavailable` | 503 | 服务暂时不可用 |
| `invalid_response` | 502 | 服务返回了不符合契约的数据 |

### 2.6 版本与兼容

- 不使用路径版本前缀。
- `/health` 返回 `version` 字段。
- 新增可选字段保持兼容；客户端必须忽略未知字段。
- 删除/改名字段视为破坏性变更，需要同步升级服务与 Lyren，或在文档中明确新契约。

### 2.7 分页

统一：

```json
{
  "ok": true,
  "data": {
    "items": [],
    "next": 20,
    "total": 123
  }
}
```

- `next` 是下一次请求的整数 `offset`，或 `null` 表示没有下一页。
- 客户端把 `next` 原样作为下一次请求的 `offset`。
- 不要用 `items.size()` 推断是否有下一页。
- `total` 可以是估计值，也可以是 `null`。
- `offset` 和 `limit` 是请求参数；`limit` 最大值由服务定义，建议 50。

### 2.8 能力协商与降级

服务用 `/capabilities` 声明自己实现了哪些可选能力。客户端必须按能力调用端点，不能假设所有端点都存在。

必需端点（任何服务都应实现）：

| 端点 | 用途 |
|---|---|
| `GET /health` | 连接与登录状态 |
| `POST /resolve` | 播放解析 |
| `GET /tracks/{id}` | 单曲详情与分享链接 |
| `GET /search?q=&type=track` | 单曲搜索 |

其余端点都是可选能力，由 `/capabilities` 对应字段为 `true` 时启用。

规则：

- `/capabilities` 本身是可选端点。没有它或请求失败时，客户端只假定必需端点可用。
- 缺失的能力字段按 `false` 处理。
- 未知字段忽略。
- 客户端只能调用能力为 `true` 的端点。
- 服务返回 `false` 的能力，即使端点存在，客户端也不能调用。
- 可选端点返回 `unsupported` 时，客户端本次会话内关闭该能力，不要重复调用。
- 新增能力字段必须向后兼容；旧客户端忽略未知字段即可。

### 2.9 时间

- `duration_ms`、`time_ms`：整数毫秒。
- `expires_at`：Unix 秒。
- 时间字段不带时区，统一 UTC。

## 3. 数据模型

### 3.1 ArtistRef

```json
{
  "id": "0gxyHStUsqpMadRV0Di1Qt",
  "uri": "spotify:artist:0gxyHStUsqpMadRV0Di1Qt",
  "name": "Rick Astley"
}
```

- `id` 必填。
- `uri` 可选；缺省时 Lyren 用 `spotify:artist:<id>`。
- `name` 必填。

### 3.2 AlbumRef

```json
{
  "id": "6XhjNHCxwuxi4X4N8lUe9S",
  "uri": "spotify:album:6XhjNHCxwuxi4X4N8lUe9S",
  "name": "Whenever You Need Somebody"
}
```

### 3.3 Track

```json
{
  "id": "4uLU6hMCjMI75M1A2tKUQC",
  "uri": "spotify:track:4uLU6hMCjMI75M1A2tKUQC",
  "title": "Never Gonna Give You Up",
  "artist": "Rick Astley",
  "artists": [
    {
      "id": "0gxyHStUsqpMadRV0Di1Qt",
      "uri": "spotify:artist:0gxyHStUsqpMadRV0Di1Qt",
      "name": "Rick Astley"
    }
  ],
  "album": {
    "id": "6XhjNHCxwuxi4X4N8lUe9S",
    "uri": "spotify:album:6XhjNHCxwuxi4X4N8lUe9S",
    "name": "Whenever You Need Somebody"
  },
  "cover": "https://i.scdn.co/image/...",
  "duration_ms": 213560,
  "explicit": false,
  "playable": true
}
```

- `artist` 是显示用的拼接字符串，多个艺人用 ` / `。
- `artists` 是结构化列表。
- `cover` 可以是空字符串。
- `playable` 表示当前账号/地区是否能播放；未知时填 `true`。

### 3.4 Card

```json
{
  "kind": "playlist",
  "id": "37i9dQZF1DXcBWIGoYBM5M",
  "uri": "spotify:playlist:37i9dQZF1DXcBWIGoYBM5M",
  "title": "Today's Top Hits",
  "subtitle": "Spotify",
  "cover": "https://i.scdn.co/image/...",
  "count": 50,
  "count_kind": "songs",
  "owned": false,
  "collectable": true
}
```

`kind`：

- `playlist`
- `album`
- `artist`

`count_kind`：

- `songs`
- `albums`
- `fans`
- `none`

`owned`：当前账号可编辑该歌单。
`collectable`：当前账号可收藏该歌单/专辑。

### 3.5 Account

```json
{
  "id": "spotify-user-id",
  "name": "Display Name",
  "avatar": "https://i.scdn.co/image/..."
}
```

### 3.6 LyricLine

```json
{
  "time_ms": 12340,
  "text": "Never gonna give you up",
  "translation": "",
  "romanization": ""
}
```

- `translation`、`romanization` 可选。
- Spotify 原生歌词只有逐行，不含翻译/音译。

### 3.7 Stream

```json
{
  "url": "https://audio-cf.spotifycdn.com/...",
  "key_hex": "d05ce1c0fb396e603be0e7c15934941f",
  "format": "OGG_VORBIS_320",
  "skip": 167,
  "expires_at": 1797149941
}
```

- `key_hex`：32 位小写十六进制，16 字节 AES key。
- `format`：`OGG_VORBIS_96|160|320`、`MP3_96|160|256|320`。
- `skip`：Ogg 为 `167`，MP3 为 `0`。
- `expires_at`：可选，URL 过期时间，Unix 秒。
- Lyren 自己拉取 CDN、AES-128-CTR 解密、Vorbis/MP3 解码；URL 过期返回 403 时会重新解析。

## 4. 端点

### 4.1 `GET /health`

响应：

```json
{
  "ok": true,
  "data": {
    "service": "spotify-local",
    "version": "0.1.0",
    "logged_in": true,
    "account": {
      "id": "...",
      "name": "...",
      "avatar": "..."
    },
    "device_name": "spotify-local"
  }
}
```

未登录时 `logged_in: false`，`account` 为 `null` 或省略。

`account` 是可选字段：

- `id`：Spotify 用户名，稳定标识，用于账号隔离
- `name`：显示名，优先使用 Spotify profile 的 display name
- `avatar`：头像 URL，可以为空
- 服务能读取账号资料时，应尽量返回显示名和头像；读取失败时可以只用用户名作为 `name`，`avatar` 留空
- 客户端应把空 `avatar` 当作没有头像，使用中性占位或音源图标

### 4.2 `GET /capabilities`

```json
{
  "ok": true,
  "data": {
    "login": true,
    "resolve": true,
    "search": {
      "tracks": true,
      "albums": true,
      "artists": true,
      "playlists": true,
      "users": false
    },
    "library": true,
    "likes": true,
    "collect": true,
    "follow": true,
    "playlist_edit": true,
    "playlist_order": true,
    "private_playlists": true,
    "artist_intro": true,
    "lyrics": true,
    "recent_plays": true,
    "recommendations": true,
    "radio": false,
    "toplists": false,
    "square": false,
    "releases": false,
    "similar": false,
    "comments": false,
    "profiles": false,
    "posts": false,
    "ranking": false,
    "offline": false,
    "lossless": false,
    "connect": false,
    "session_import": true,
    "qr_login": false
  }
}
```

Lyren 根据这个关闭 UI 入口。服务返回 `false` 的能力，Lyren 不能调用对应端点。

能力与端点对照：

| 能力 | 相关端点 |
|---|---|
| `login` | `/login/start`, `/login/poll`, `/logout` |
| `resolve` | `/resolve` |
| `search.tracks` | `/search?type=track` |
| `search.albums` | `/search?type=album` |
| `search.artists` | `/search?type=artist` |
| `search.playlists` | `/search?type=playlist` |
| `library` | `/library/playlists` |
| `likes` | `/library/liked`, `/like` |
| `artist_intro` | `/artists/{id}/intro` |
| `lyrics` | `/lyrics/{id}` |
| `recommendations` | `/home` |
| `recent_plays` | `/recent` |
| `toplists` | `/toplists` |
| `square` | `/categories`, `/square` |
| `releases` | `/releases` |
| `similar` | `/similar` |
| `collect` | `/collect` |
| `follow` | `/follow` |
| `playlist_edit` | `POST/DELETE /playlists/{id}/tracks` |
| `playlist_order` | `/playlists/{id}/reorder` |

参考服务当前实现的状态：

- 已实现并声明为 `true`：`login`, `resolve`, `search`, `library`, `likes`, `collect`, `follow`, `playlist_edit`, `playlist_order`, `private_playlists`, `artist_intro`, `lyrics`, `recommendations`, `session_import`
- 仍为 `false`：`recent_plays`, `radio`
- 与 Lyren 无关或 Spotify 不提供：`comments`, `profiles`, `posts`, `ranking`, `offline`, `lossless`, `connect`

### 4.3 登录

Lyren 客户端当前不调用这些登录端点：它在账号对话框保存 `service_url` / `service_token`，只通过 `/health` 读取登录状态。`/login/start` 和 `/login/poll` 供服务自己的控制菜单或其他客户端使用。

#### `POST /login/start`

响应：

```json
{
  "ok": true,
  "data": {
    "url": "https://accounts.spotify.com/authorize?...",
    "expires_at": 1797149941
  }
}
```

服务在 `127.0.0.1:5588/login` 接收回调。

#### `GET /login/poll`

响应：

```json
{
  "ok": true,
  "data": {
    "status": "waiting"
  }
}
```

`status`：

- `waiting`
- `ok`
- `error`

成功：

```json
{
  "ok": true,
  "data": {
    "status": "ok",
    "account": {
      "id": "...",
      "name": "...",
      "avatar": "..."
    }
  }
}
```

失败：

```json
{
  "ok": true,
  "data": {
    "status": "error",
    "message": "authorization denied"
  }
}
```

#### `POST /logout`

清除服务里的 Spotify session。

### 4.4 搜索

```http
GET /search?q=<query>&type=track|album|artist|playlist&offset=0&limit=20
```

`type=track` 返回 `Track` 列表；其他类型返回 `Card` 列表。

```json
{
  "ok": true,
  "data": {
    "items": [],
    "next": null,
    "total": 0
  }
}
```

### 4.5 详情

#### `GET /tracks/{id}`

返回 `Track`。

#### `GET /albums/{id}`

```json
{
  "ok": true,
  "data": {
    "album": {
      "id": "...",
      "uri": "spotify:album:...",
      "title": "...",
      "artist": "...",
      "artists": [],
      "cover": "...",
      "date": "1987-11-16",
      "company": "",
      "about": "",
      "total": 10
    },
    "tracks": []
  }
}
```

#### `GET /artists/{id}`

```json
{
  "ok": true,
  "data": {
    "artist": {
      "id": "...",
      "uri": "spotify:artist:...",
      "name": "...",
      "avatar": "...",
      "about": "",
      "followed": false,
      "follows": -1,
      "listeners": -1
    }
  }
}
```

#### `GET /artists/{id}/songs?offset=&limit=`

返回 Spotify 官方 Popular 热门歌曲，通常 10 首左右；`next` 为 `null`，`offset` / `limit` 可以忽略。这不是完整 discography。

#### `GET /artists/{id}/albums?offset=&limit=`

返回 `Card` 分页，`kind=album`。参考服务按 release group 分页：

- `total` 是 release group 数
- `next` 是下一组 release group 的 `offset`
- 每组可以展开为多张专辑/单曲卡片

#### `GET /artists/{id}/intro`

```json
{
  "ok": true,
  "data": {
    "sections": [
      {
        "heading": "About",
        "text": "..."
      }
    ]
  }
}
```

#### `GET /playlists/{id}?offset=&limit=`

```json
{
  "ok": true,
  "data": {
    "playlist": {
      "id": "...",
      "uri": "spotify:playlist:...",
      "title": "...",
      "creator": "...",
      "creator_id": "...",
      "cover": "...",
      "about": "...",
      "tags": [],
      "play_count": -1,
      "subscribed_count": -1,
      "count": 50,
      "collected": false,
      "commentable": false,
      "collectable": true,
      "owned": false
    },
    "tracks": {
      "items": [],
      "next": null,
      "total": 50
    }
  }
}
```

### 4.6 资料库

```http
GET /library/playlists
GET /library/liked?offset=&limit=
GET /library/collected/playlists
GET /library/collected/albums
GET /library/followed-artists
```

返回 `Card` 或 `Track` 分页。参考服务的具体形态：

- `GET /library/playlists` 返回 `liked` 和 `items`：
  ```json
  {
    "ok": true,
    "data": {
      "liked": { "kind": "playlist", "id": "liked", "title": "Liked Songs", "count_kind": "songs" },
      "items": []
    }
  }
  ```
- `GET /library/liked` 返回 `Track` 分页：`{items, next, total}`
- 其余资料库端点返回 `Card` 列表：`{items: []}`

分页约定：

- `/library/liked` 支持 `offset` / `limit`，返回 `items`、`next`、`total`
- `/library/playlists`、`/library/collected/playlists`、`/library/collected/albums`、`/library/followed-artists` 参考服务返回单页，最多 100 条；`offset` / `limit` 可以忽略
- 客户端不应依赖超出单页上限的数据；需要完整目录时应重新读取或由服务扩展分页

### 4.7 歌词

```http
GET /lyrics/{track_id}
```

```json
{
  "ok": true,
  "data": {
    "synced": true,
    "lines": [
      {
        "time_ms": 0,
        "text": "..."
      }
    ]
  }
}
```

没有歌词时返回空 `lines`，`synced:false`。

### 4.8 播放解析

```http
POST /resolve
```

请求：

```json
{
  "track": "spotify:track:4uLU6hMCjMI75M1A2tKUQC",
  "bitrate": 320
}
```

`bitrate` 可选：`96`、`160`、`320`。

响应：

```json
{
  "ok": true,
  "data": {
    "track": {
      "id": "4uLU6hMCjMI75M1A2tKUQC",
      "uri": "spotify:track:4uLU6hMCjMI75M1A2tKUQC",
      "title": "Never Gonna Give You Up",
      "artist": "Rick Astley",
      "artists": [],
      "album": {
        "id": "...",
        "name": "..."
      },
      "cover": "...",
      "duration_ms": 213560,
      "explicit": false,
      "playable": true
    },
    "stream": {
      "url": "https://...",
      "key_hex": "...",
      "format": "OGG_VORBIS_320",
      "skip": 167,
      "expires_at": 1797149941
    }
  }
}
```

`track` 用于 `--open` 和直接播放时构造 Lyren `Track`。

`stream.expires_at` 是可选字段；服务不返回时，Lyren 会在 CDN 返回 403 时重新调用 `/resolve`。

### 4.9 写操作

#### `POST /like`

```json
{ "track": "spotify:track:...", "on": true }
```

响应：

```json
{ "ok": true, "data": { "on": true } }
```

#### `POST /collect`

```json
{ "kind": "album|playlist", "id": "...", "on": true }
```

#### `POST /follow`

```json
{ "artist": "...", "on": true }
```

#### `POST /playlists`

```json
{ "name": "My playlist", "private": false }
```

返回新 `Card`。`private` 为 `true` 时服务应创建私有歌单。

#### `PATCH /playlists/{id}`

```json
{ "name": "New name", "private": true }
```

`private` 可选。返回更新后的 `playlist` `Card`。

#### `DELETE /playlists/{id}`

从资料库移除歌单。返回：

```json
{ "ok": true, "data": { "deleted": true } }
```

#### `POST /playlists/{id}/tracks`

```json
{
  "tracks": ["spotify:track:...", "..."]
}
```

- 单次建议不超过 100 首。
- 参考服务追加到歌单末尾；需要指定位置时先添加再调用 `/reorder`。
- 返回实际写入数量：

```json
{ "ok": true, "data": { "written": 3 } }
```

#### `DELETE /playlists/{id}/tracks`

```json
{
  "tracks": ["spotify:track:...", "..."]
}
```

返回实际移除数量：

```json
{ "ok": true, "data": { "removed": 2 } }
```

#### `POST /playlists/{id}/reorder`

```json
{
  "tracks": ["spotify:track:...", "..."]
}
```

- `tracks` 是歌单的完整目标顺序。
- 服务按给定顺序读回并确认。
- 返回实际移动数量：

```json
{ "ok": true, "data": { "moved": 4 } }
```

写操作只在 `playlist_edit` / `playlist_order` 为 `true` 时调用。

### 4.10 `GET /home`

首页与推荐。只有 `recommendations: true` 时客户端才调用。

响应：

```json
{
  "ok": true,
  "data": {
    "sections": [
      {
        "id": "daily",
        "title": "Daily Mixes",
        "items": []
      },
      {
        "id": "spotify:section:...",
        "title": "Made for you",
        "items": []
      }
    ]
  }
}
```

- `items` 是 `Card` 列表，只包含音乐内容：playlist、album、artist。
- 服务端必须过滤播客、有声书、视频和广告。
- `id` 是稳定标识；`daily` 表示每日推荐，其余 id 由服务定义。
- `title` 是展示文字；客户端可以本地化或覆盖。
- 客户端可以只消费自己认识的 section，未知 section 可以忽略或按 `title` 渲染。
- 没有推荐时返回空数组，不要返回错误。

参考服务的做法：

- 把 Spotify 的 Daily Mix 单独放进 `daily` section
- 把其余音乐 section 按标题和顺序返回
- 跳过只有单张卡片的 baseline section，避免推荐页被噪声占满

### 4.11 可选端点

以下端点只有在 `capabilities` 为 `true` 时 Lyren 才调用：

```http
GET /home
GET /toplists
GET /categories
GET /square?category=
GET /releases?tab=
GET /radio?seed=
GET /similar?track=
GET /recent?offset=&limit=
```

## 5. 写操作一致性

写操作必须：

- 检查当前账号与发起请求时一致。
- 不自动重放。
- 读回确认实际结果。
- 部分失败返回实际完成数量。
- 旧会话的迟到响应不能修改当前状态。

Lyren 侧仍按现有 Provider 写回规范处理。

## 6. 缓存与密钥

- 服务可以缓存加密音频文件，但不得持久化 `key_hex`。
- `key_hex` 只放内存。
- Lyren 缓存的是密文，不是解密后的音频。
- Spotify 不支持离线播放；`offline` 能力必须为 `false`。

## 7. 安全

- 只绑定 `127.0.0.1`。
- service token 可选，但本地多用户/多进程环境建议设置。
- 不记录 `key_hex`、Spotify token、完整 CDN URL。
- 不在响应中返回 Spotify token。
- `/login/start` 返回的 URL 可以给用户浏览器；不要记录完整 query。
- 错误信息不要包含 token/key。

## 8. 契约测试

服务端和 Lyren 侧应共用一组 fixture：

```text
fixtures/
  health.json
  capabilities.json
  track.json
  card.json
  page.json
  lyrics.json
  resolve.json
  error-auth-required.json
```

测试内容：

- 必填字段存在
- 类型正确
- `ok` 正确
- 错误码映射
- 未知字段被忽略
- 分页 `next`/`total`
- `key_hex` 格式
- `skip` 与 `format` 一致

## 9. 外部服务与 Lyren 责任

外部服务负责：

- Spotify 登录与 token 刷新
- pathfinder / color-lyrics
- audio key / CDN URL
- 把数据转换成本文档定义的 JSON

Lyren 负责：

- 只调用本契约定义的端点
- 用 `/capabilities` 判断哪些功能可用
- 服务未运行时显示“Spotify 服务不可用”，不要让用户以为 Lyren 已内置 Spotify
- 不依赖任何具体服务实现的私有结构

## 10. 非目标

本文档不定义：

- Spotify 视频/播客
- 评论
- 听众主页/关注/粉丝
- 动态/帖子
- 听歌排行
- Spotify Connect
- 离线/pin
- 免费账号
- Spotify lossless
