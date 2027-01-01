# Changelog

## [0.1.16](https://github.com/huxint/lyren/compare/v0.1.15...v0.1.16) (2027-01-01)


### Bug Fixes

* **ui:** show recommended covers on Daily mix card when signed out ([911519f](https://github.com/huxint/lyren/commit/911519fffed61cc27bc4212ec615aeaa4087b8dd))

## [0.1.15](https://github.com/huxint/lyren/compare/v0.1.14...v0.1.15) (2026-12-31)


### Features

* **local:** add album grouping, sorting, and date sections ([409d9f7](https://github.com/huxint/lyren/commit/409d9f718f715f1aff1c9662a178d5a91a44c196)), closes [#51](https://github.com/huxint/lyren/issues/51)
* **playback,settings:** add configurable default audio quality ([5edd07d](https://github.com/huxint/lyren/commit/5edd07d81e4475eb4ee03f7f388243c081b7a547))
* **ui,settings:** add staggered motorized EQ wave and tactile fader spring physics ([c6f2672](https://github.com/huxint/lyren/commit/c6f2672ceb72a806ce92581ea72027769a244dfe))
* **ui,settings:** upgrade settings pickers, overlays, and tactile faders ([467ed1e](https://github.com/huxint/lyren/commit/467ed1e2ceb8196ee3fa1b7079f05daab1224391))


### Bug Fixes

* **matcher:** use trivial Span instead of std::pair in thread_local inplace_vector ([06367d8](https://github.com/huxint/lyren/commit/06367d8311eaacfba83ea78c6aa6d94ea506fa64)), closes [#49](https://github.com/huxint/lyren/issues/49)
* **playback,local:** fix async races, radio rewind, local search, and playlist export ([89bb519](https://github.com/huxint/lyren/commit/89bb5199b62bef3fd3b1082a68612d3f1b3a3c25))
* **ui,settings:** reserve chevrons-up-down for wheel-steppable selectors ([73432ba](https://github.com/huxint/lyren/commit/73432ba3b5ae4f8f7b72fb4712d0f7420299c1c3))


### Refactoring

* **local:** make local library a resident feature instead of a platform ([ee30539](https://github.com/huxint/lyren/commit/ee305391fdc5afaa240c94bc3445c9c6e1139e17))
* **ui,settings:** trim redundant setting descriptions and tighten hints ([845ec73](https://github.com/huxint/lyren/commit/845ec73ead57572c3fbd8966e02b2136d9f7f2c3))
* **ui:** remove drop shadows from shared UI components and overlays ([1378758](https://github.com/huxint/lyren/commit/1378758f6f6d8e015d42ea921642864cc0b9ea25))

## [0.1.14](https://github.com/huxint/lyren/compare/v0.1.13...v0.1.14) (2026-12-27)


### Features

* **playback,ui:** hot-swap audio quality, persist per-track speed, and polish menus ([4f6b2e6](https://github.com/huxint/lyren/commit/4f6b2e62be82bb28520ddd2053bbb66dff6b7534))
* **playback,ui:** persist per-track audio quality, switch seamlessly, and simplify crossfade ([432381f](https://github.com/huxint/lyren/commit/432381fbbd969b39ae5c82929a9f162e886e84dd))
* **ui,settings:** add cascading submenus, refine pickers, theme, and recommend cards ([8ef5f53](https://github.com/huxint/lyren/commit/8ef5f53755339bdd5ff4d9f9a46a361f44b2d019))

## [0.1.13](https://github.com/huxint/lyren/compare/v0.1.12...v0.1.13) (2026-12-26)


### Features

* **playback,ui:** switch audio quality from the active track instead of Settings ([89919f4](https://github.com/huxint/lyren/commit/89919f464768c490b540a8a68bb990d850810945))
* **ui,settings:** add configurable mouse scroll speed ([05aece7](https://github.com/huxint/lyren/commit/05aece773f1470f2e8a3093146e2b662732c37fd))


### Bug Fixes

* **audio,playback:** restore HTTP 403 URL retry and guard gapless speed changes ([8d9e032](https://github.com/huxint/lyren/commit/8d9e0320020067d8faa4bf7570722486be64efa3))
* **browser,view:** guard playlist reorder/close_local_playlist and rebind search_page switches ([7860f88](https://github.com/huxint/lyren/commit/7860f88be2c9a1bbc545bb599988dddc7ad77dc6))
* **gnome-shell:** preserve pre-drag position when Escape cancels floating drag ([b5576db](https://github.com/huxint/lyren/commit/b5576db477aead568eebedbca3a52dba77782ffd))
* **kugou:** filter playhistory tombstones, sort recent plays by time, and classify type=1 playlists as collected ([eaed429](https://github.com/huxint/lyren/commit/eaed4297c850db6e471d5ee31e35b1f3f67af38f))
* **kugou:** sort account playlists by server position and fix reorder/heartbeat ([#45](https://github.com/huxint/lyren/issues/45)) ([8489a74](https://github.com/huxint/lyren/commit/8489a7462ec0de2c6200f5f8c678e26f935f789f))
* **liked,providers:** resolve liked songs cover across all platforms ([f201913](https://github.com/huxint/lyren/commit/f20191322ab546a32aecd7b4e9b143f831cd09e0))
* **lyrics:** require timed lines in YRC and bracket timing detection ([3df2fa9](https://github.com/huxint/lyren/commit/3df2fa9acf6c793fef9b3a02eab0685fdc97a0a4))
* **model:** fix import co_await crash, teardown race, credential erasure, pins swap, and comments tab ([9e8ba39](https://github.com/huxint/lyren/commit/9e8ba3970ab70582ee06cc88a3ddd46e0f920361))
* **playback,ui:** keep quality switcher visible across widths and preserve trial reload state ([b20dfb5](https://github.com/huxint/lyren/commit/b20dfb502ee83fc733e14b273790aecd4c2df864))
* **playback:** isolate previous track position and lyrics on track switch ([#46](https://github.com/huxint/lyren/issues/46)) ([abb25cf](https://github.com/huxint/lyren/commit/abb25cf11c92783864e601cdc047ee7117feb77b))
* **providers:** fix privileges, uid tracking, lyrics, auth, credits, and pagination ([fef214f](https://github.com/huxint/lyren/commit/fef214fac9beaf5f1a1978e2b235cc6ec6bcf142))
* **ui,text,gfx:** fix atlas bounds, emoji spacing, RTL hit-test, menus, shadows, and GPU choice ([b55ac99](https://github.com/huxint/lyren/commit/b55ac9937407d0afe76892c2c735f77bd0b80748))
* **view:** prevent null derefs, UAFs, OOB reads, and stale state ([09ee0dd](https://github.com/huxint/lyren/commit/09ee0dd7f0de55d48bf538bc7f9b07739042c739))

## [0.1.12](https://github.com/huxint/lyren/compare/v0.1.11...v0.1.12) (2026-12-26)


### Features

* **desktop,dbus:** add GNOME Wayland fallback, dbusmenu tray, and lyrics presenter extension ([e7b5ffd](https://github.com/huxint/lyren/commit/e7b5ffd867dcb6d50bc8d92801d640a1080db9b5))
* **gnome,ui:** manage bundled GNOME Shell lyrics extension from Settings ([8b8236d](https://github.com/huxint/lyren/commit/8b8236deda410c9ffd9980e9add078613065f3c5))
* **nix:** support Nix and NixOS flake ([#42](https://github.com/huxint/lyren/issues/42)) ([4709a1b](https://github.com/huxint/lyren/commit/4709a1b4e806f8f131f6bb7b92e64da8fec09aa0))
* **settings,cli:** add full user data purge on exit and --purge flag ([5df7367](https://github.com/huxint/lyren/commit/5df7367f4b555e4cacbf9d5548cbfc1f3650e4c3))
* **ui,desktop:** preview sample lyrics in settings and tune Dynamic Island hover ([05a3f27](https://github.com/huxint/lyren/commit/05a3f27fcc032ff69c6409e19344f5e3e413d928))


### Bug Fixes

* **audio:** support ScopedFtzDaz on aarch64 and non-x86 targets ([4b7d0d1](https://github.com/huxint/lyren/commit/4b7d0d12fa048ba1195f9ea83989a644ae54d25d))
* **gnome,sys:** harden extension D-Bus lifecycle and purge teardown ([1f5209d](https://github.com/huxint/lyren/commit/1f5209d5d89d2dc6abfbb6d12d7eabe5178bdd86))
* **ui,gfx:** smooth stage cover sizing and lift 255 px clip-feather cap ([b368267](https://github.com/huxint/lyren/commit/b3682671e6c90ed2ef5d61586b0f8eb1e323eed1))
* **ui,local:** suppress tooltips over menus, guard zero arcs, and set local stream format ([9ccacf7](https://github.com/huxint/lyren/commit/9ccacf72f447a96ca59bb7157dc8571bcbcb670d))
* **ui:** prevent retry button from overlapping empty-list error detail ([34f062c](https://github.com/huxint/lyren/commit/34f062c00ea4789846543508d302c1478df56fd7))


### Refactoring

* **ui:** replace metadata pills with inline text and refine layout spacing ([7adebdd](https://github.com/huxint/lyren/commit/7adebdd0c718d8b410e3d58120e6f510a2650fdb))
* **ui:** simplify recommend Bento cards and preserve titles at narrow widths ([d5d40c1](https://github.com/huxint/lyren/commit/d5d40c1bdd1e5fdf8b89ddad5accfe30b4034711))

## [0.1.11](https://github.com/huxint/lyren/compare/v0.1.10...v0.1.11) (2026-12-23)


### Features

* **kugou:** support KuGou Concept Edition sign-in and VIP detection ([d35d4dc](https://github.com/huxint/lyren/commit/d35d4dc9890a79f7792e7a52fb58988a52804284))
* **ui:** navigate and play tracks in filtered display order ([4f17cde](https://github.com/huxint/lyren/commit/4f17cdedbbcb5d21d5f518a6c1faea22fcd3877f))
* **ui:** redesign desktop lyrics settings and listening stats ([1a969a1](https://github.com/huxint/lyren/commit/1a969a1025b120d1b83acad3d6082ac33aa8cd00))


### Bug Fixes

* **images:** cancel evicted downloads and redraw only affected surfaces ([770091e](https://github.com/huxint/lyren/commit/770091e60e023001f2f5ed1cb37177acaabf18e2))
* **kugou:** harden playlist ownership, cache isolation, and stream fallbacks ([8378eee](https://github.com/huxint/lyren/commit/8378eee2f89f4564becc8c9e1e9fcccf18e93b42))
* **kugou:** request valid stream qualities and downgrade denied tiers ([f147108](https://github.com/huxint/lyren/commit/f147108e42c721f5fa8f11dd68c8b940b7b01375))
* **kugou:** tolerate shielded playlist tracks and load collected playlists ([77a6909](https://github.com/huxint/lyren/commit/77a69092fa44a6b52e2dca886ef85bfdebe9b354))
* **local:** prevent tag reads from triggering rescans and reuse search results ([a5652b7](https://github.com/huxint/lyren/commit/a5652b792227599fb9ff4cbb18b786d0f848a90f))
* **media:** isolate tracks and library state by server instance ([b030b85](https://github.com/huxint/lyren/commit/b030b854eb3da17ac0a685f18bf725ab40dc850d))
* **playback:** cancel obsolete stream and prefetch tasks ([a331814](https://github.com/huxint/lyren/commit/a331814b5d7a29f5c2108ed148213aa09eb4f0bc))
* **playlists:** restore removed songs without overwriting later edits ([61e16c9](https://github.com/huxint/lyren/commit/61e16c9dbeb2676e7927b223c8aae845e0f0d682))
* **ui,gfx:** align plucked progress overlays and fix light-mode scrubber contrast ([4e10032](https://github.com/huxint/lyren/commit/4e10032c52871875c4c89ae0d85b83cfbbbb477b))
* **ui:** keep track menus scoped to the originating song and page ([9432058](https://github.com/huxint/lyren/commit/9432058e5c4959793079fa190ac910cf8831c0a3))
* **ui:** retain text selection across input events and support modal paging ([b45136d](https://github.com/huxint/lyren/commit/b45136d73dbf0b5315a14aa8e9b9e4cb61a588ca))


### Performance

* **cache:** clear audio asynchronously and protect offline downloads ([ca2f392](https://github.com/huxint/lyren/commit/ca2f392de4c930e161678884cc7af13f4426b577))
* **http:** coalesce worker wakeups and batch transfer cancellations ([822293b](https://github.com/huxint/lyren/commit/822293b5be9608754439c4090c0aeb3847d7f707))
* **library:** deduplicate overlapping pages incrementally ([a611bde](https://github.com/huxint/lyren/commit/a611bde7e2f950cb01e5bf97e9422f463c168563))
* **lyrics:** skip redundant sorting and merge sparse translations in place ([3a1798e](https://github.com/huxint/lyren/commit/3a1798ee50e7da4ea514f7f065e204221f6d75aa))
* **playback:** move queued tracks and bound shuffle selection work ([bd43bac](https://github.com/huxint/lyren/commit/bd43bac7d4115a8c78208bc715d83fbbf76536b5))
* **state:** size JSON buffers for cached queue and history data ([3f0a4b2](https://github.com/huxint/lyren/commit/3f0a4b285c52b40090930d3e10298e735a0d27f9))
* **ui:** render visible playlists and reuse text buffers ([5c7d0ca](https://github.com/huxint/lyren/commit/5c7d0ca7372729f4855344727884fbabee32dace))


### Refactoring

* **ui:** simplify the desktop lyrics preview in settings ([2bd6e38](https://github.com/huxint/lyren/commit/2bd6e389008b12286afcabaeb230c42fb2ca379b))

## [0.1.10](https://github.com/huxint/lyren/compare/v0.1.9...v0.1.10) (2026-12-21)


### Features

* **audio,ui:** add PipeWire exclusive output mode ([42139ca](https://github.com/huxint/lyren/commit/42139ca33a9f0dc4cff5862c825b494d8a21674c))
* **gfx,ui:** add GPU clip-edge feathering, radial primitive, and shared UI utilities ([0c68dc2](https://github.com/huxint/lyren/commit/0c68dc202d7c370ad02fd316130776bb8158b025))
* **ui:** collapse sidebar in Settings, align chrome, and migrate scroll fades to shader feathering ([36925a2](https://github.com/huxint/lyren/commit/36925a2a283332195a997f4809d25e4bfa9c580e))
* **ui:** polish player bar, track row links and actions, and stage lyric feathering ([2e2691a](https://github.com/huxint/lyren/commit/2e2691a1740fb7fbde2fd2bb015a8285470543d9))


### Bug Fixes

* **audio:** guard exclusive stream reuse and non-streaming pause ([9d2a095](https://github.com/huxint/lyren/commit/9d2a095f467063eaf0600506409a3cb58831742c))
* **gfx,ui:** harden clip feathering, optimize hot paths, and strip decorative chrome ([d5ba587](https://github.com/huxint/lyren/commit/d5ba5874d61b7070f78ab52557202e3e43974c7e))
* **images,stage:** keep preloaded adjacent covers hot and crisp on track switch ([29be394](https://github.com/huxint/lyren/commit/29be3944e290a9578a8979514bd3f59bfdc5a8f9))
* **ui:** stop Bento sleeve cover flicker on startup ([9b7a6a6](https://github.com/huxint/lyren/commit/9b7a6a638df06dc04798c20851eee862b3358eac))


### Refactoring

* **images,stage:** simplify cover warming and retry transient preload failures ([217f306](https://github.com/huxint/lyren/commit/217f30656deb17e326d30b2f15c76008ff5b1bd8))
* remove track change desktop notifications ([0166e3c](https://github.com/huxint/lyren/commit/0166e3c025654d67d0f82c0817a05fc5836cea90))
* **ui:** modularize Pages by domain, add direct card playback, and refine Bento artwork ([893a9be](https://github.com/huxint/lyren/commit/893a9bef8b61729d6762aefab0cf3cf51e0a6e5c))
* **ui:** remove scroll-edge feathering outside stage lyrics ([f485003](https://github.com/huxint/lyren/commit/f485003d00162a8880d43f3e1d983ecdfaa585f9))
* **ui:** use bare icon actions in Services settings and isolate test XDG dirs ([c2d44c9](https://github.com/huxint/lyren/commit/c2d44c973f3ad06ba31d353f04f41ad5267ec20d))

## [0.1.9](https://github.com/huxint/lyren/compare/v0.1.8...v0.1.9) (2026-12-16)


### Features

* **ui:** redesign recommend hero as editorial Bento grid with direct playback ([bc62836](https://github.com/huxint/lyren/commit/bc6283616228e98d6fd184cc3c9c9776430df8cf))


### Bug Fixes

* **probe:** try multiple candidate playlists in smoke check ([276ecb1](https://github.com/huxint/lyren/commit/276ecb11d8a3b6c4eb3374ba5dcb5520216aac2a)), closes [#37](https://github.com/huxint/lyren/issues/37)
* **ui:** align played chorus marker with progress wave curve ([8c12ec1](https://github.com/huxint/lyren/commit/8c12ec13d3345a8df188ce3cf2f04374dd12f3f2))
* **ui:** place modal header actions clear of close button ([23536c9](https://github.com/huxint/lyren/commit/23536c9e634fc563978cafb29fea01aef2ea85c4))


### Refactoring

* **ui:** remove recommend sticky dock and shell sheet borders ([cfb96f3](https://github.com/huxint/lyren/commit/cfb96f3ae883b84645c700fa362f14bebbcab546))

## [0.1.8](https://github.com/huxint/lyren/compare/v0.1.7...v0.1.8) (2026-12-14)


### Features

* **bodian:** add clear Hi-Res FLAC streams, playlist privacy and description editing, and reply context ([ab99e28](https://github.com/huxint/lyren/commit/ab99e28cc7bc2d3edb6ede136580d52b319a9a59))
* **bodian:** add daily recommendations, radar, artist follow status, and profile age ([579f58b](https://github.com/huxint/lyren/commit/579f58b871e9e209dcf1091f114df67b38605247))
* **bodian:** expand new release language categories ([d962bbf](https://github.com/huxint/lyren/commit/d962bbfda429c877734b4beca0e013b4481d3d67))
* **kugou:** add artist follows, own profile, ranking, cloud, recent plays, and radar ([fba6551](https://github.com/huxint/lyren/commit/fba6551c65e0fbefbfbc0ef3124eb11523c6cce7))
* **kugou:** add chorus, personal FM, comments write, playlist actions, and exclusions ([62e20e3](https://github.com/huxint/lyren/commit/62e20e344e4fadf5d4eafe65e80a561f53ddd5b6))
* **kugou:** add master and Ogg streams, album collection, comment likes, cloud deletion, and song credits ([4749f73](https://github.com/huxint/lyren/commit/4749f73d19619e788e1a3844e9af4e6aa5279b5d))
* **media:** add master quality, track entitlements, song credits, radio modes, and cloud quota types ([d96147c](https://github.com/huxint/lyren/commit/d96147cf9826728358c240f6a706d783b467c717))
* **model,store:** persist lyric preferences and wire Subsonic covers, lyric candidates, and stream specs ([5156285](https://github.com/huxint/lyren/commit/5156285475893b99cdc0307b7932501a81675493))
* **ncm:** add chorus highlights and private radar playlist ([14d85d2](https://github.com/huxint/lyren/commit/14d85d26457719fc2a04fd91e7dc6a3f1f680a99))
* **ncm:** add master quality, radio modes, FM exclusions, cloud deletion, and song credits ([d0faa83](https://github.com/huxint/lyren/commit/d0faa8369c5b7d620ee2586f0737d8f1b3e27b6f))
* **probe:** add recent, cloud, ranking, QR method, and Subsonic commands ([f0e093a](https://github.com/huxint/lyren/commit/f0e093a6102e91f7dd48d35722959dccc5f6dcaa))
* **probe:** support master quality, stream telemetry, radio modes, cloud quota, and default Subsonic instance ([8667438](https://github.com/huxint/lyren/commit/86674385b487368fcc786fa106e82afc9e1820c2))
* **qishui:** add scene square categories, chorus highlights, and Western releases ([8f9eca1](https://github.com/huxint/lyren/commit/8f9eca17ee7b97fa156c5e5dcf9fee30875cb492))
* **qishui:** add stream loudness gain and lyric translation merging ([42941ec](https://github.com/huxint/lyren/commit/42941ecebb7bcd53d242c65be041c7faa83852fc))
* **qishui:** add user search, daily playlists and dislike, heartbeat, playlist privacy, and song credits ([b3d2def](https://github.com/huxint/lyren/commit/b3d2def5e9b89ee5fbb3db6241a7ead9c9aa18ab))
* **qq:** add master and Ogg streams, radio modes, heartbeat, song credits, and WeChat renewal fix ([b9dc01e](https://github.com/huxint/lyren/commit/b9dc01ecbfc60ac5eff7f6b9685c6675ce75a934))
* **qq:** add WeChat QR login, Hi-Res FLAC, daily dislike, and user follow ([352abbd](https://github.com/huxint/lyren/commit/352abbd8ed735312807c66e333697d542c21b382))
* **subsonic:** add OpenSubsonic provider and protocol tests ([c6e125f](https://github.com/huxint/lyren/commit/c6e125ff49a22b5f68524514e6ef18809345783a))
* **subsonic:** integrate multi-instance servers into config, models, and UI ([c18f852](https://github.com/huxint/lyren/commit/c18f852408e09415878d190143f28ef52d537953))
* **subsonic:** resolve cover URIs dynamically, support POST queries, and parse song credits ([f0dcb58](https://github.com/huxint/lyren/commit/f0dcb58aefef2f5222a16fb62264d1134fe97e2f))
* **ui:** add song info, playlist privacy editing, lyric timing and switching, chorus seek, and secret inputs ([ed8cb56](https://github.com/huxint/lyren/commit/ed8cb56813d87a7be0ad40c5f55bb7f6f01616b8))
* **ui:** display sharp profile backgrounds with full-image viewer ([107a72f](https://github.com/huxint/lyren/commit/107a72fb74568ab358b3b883dc3a9651d55be70b))
* **ui:** share one window-space shimmer sweep across all skeletons ([a7d3225](https://github.com/huxint/lyren/commit/a7d32253157e4c41874a1ae1c4e99f595afe1363))


### Bug Fixes

* **kugou,audio,gfx:** fix delete_comment UB and TSan build/startup failures ([1f441d4](https://github.com/huxint/lyren/commit/1f441d42f9b2ec9efc8ff1216f6bf1941a32a625))
* **kugou:** sign gateway track search and preserve public playlist artist metadata ([7a324d8](https://github.com/huxint/lyren/commit/7a324d81386e60ad0aad02a810921081e4913b8a)), closes [#21](https://github.com/huxint/lyren/issues/21)


### Performance

* optimize build flags, audio DSP, rendering, text, and core I/O ([5dd9c41](https://github.com/huxint/lyren/commit/5dd9c41f6234585abdcb6600dcd489939054fff1))

## [0.1.7](https://github.com/huxint/lyren/compare/v0.1.6...v0.1.7) (2026-12-12)


### Features

* **ui:** unify optical alignment rails, symmetry, and typography metrics ([e474d6f](https://github.com/huxint/lyren/commit/e474d6f05e57fb7928e5067d41c5d4ac3e624aca))


### Bug Fixes

* **qq:** fall back to DoSearchForQQMusicLite on 2001 and defer startup lyrics until sessions load ([9457b88](https://github.com/huxint/lyren/commit/9457b881fa249d1787fa718a36411ddc1bbb94b8))
* **ui:** align compact stage, player bar, narrow pages, and modals ([cddf6e3](https://github.com/huxint/lyren/commit/cddf6e3a42ecf0b9bdec51ca4deb997a539edc56))


### Performance

* **images:** cache covers on disk and eliminate redundant fetches ([63640ad](https://github.com/huxint/lyren/commit/63640ad2dfc3b83f16d61e8d64e71506276d23b3))
* reduce memory overhead and polish motion and pointer interactions ([17d3f33](https://github.com/huxint/lyren/commit/17d3f33ee085b041fee1302e9c85728ad82be633))

## [0.1.6](https://github.com/huxint/lyren/compare/v0.1.5...v0.1.6) (2026-12-11)


### Features

* **ui:** animate stage secondary lyric expansion and fade ([6fff17d](https://github.com/huxint/lyren/commit/6fff17dd45cc4216e12b3779d711973bb8a53ad7))
* **ui:** spring-morph Private FM layout across resize breakpoints ([cd793ec](https://github.com/huxint/lyren/commit/cd793ec52efb0b20ba960f8203a363544a6aa794))


### Bug Fixes

* **local:** escape JSON control chars and remove control delimiter in album_id ([2ac6180](https://github.com/huxint/lyren/commit/2ac6180045d60cd5e1c87ec026af4a009cda295c))
* **paths:** percent-encode file:// URIs and reject missing --open paths ([3cb09ed](https://github.com/huxint/lyren/commit/3cb09edb5690de012917ec6ee25231baab4a1b00))
* **ui:** adapt Private FM layout to short viewports without clipping controls ([5b13aa0](https://github.com/huxint/lyren/commit/5b13aa0bd13a3586c33282fa94d607423a7fd5da))
* **ui:** compress and fold overflowing tab bars into a More menu ([17322c3](https://github.com/huxint/lyren/commit/17322c33be651edb45c6dc7e92897328df22cbf8))
* **ui:** let Escape dismiss the queue panel before closing stage ([9721a1b](https://github.com/huxint/lyren/commit/9721a1b92ea7463768baa5f3438d69bb7e456f64))
* **ui:** preserve focus granted during a same-frame click ([bf0548d](https://github.com/huxint/lyren/commit/bf0548d1d3a54ddbb30784aa095772d145c389d1))
* **ui:** preserve stage lyric scroll anchor across layout rebuilds ([0d0599b](https://github.com/huxint/lyren/commit/0d0599ba8cdd7a74326a2ea955a8a2885a31d4af))
* **ui:** show search failure subtitle instead of Searching on error ([accca95](https://github.com/huxint/lyren/commit/accca95a28ea815f5347efb03a6dbeaa1b594e4c))


### Performance

* **gfx:** stream PNG exports and reuse GPU readback buffers ([f607c14](https://github.com/huxint/lyren/commit/f607c144aaff89deba6be54f706e29d1a2aad448))
* reduce playlist, rendering and cache overhead ([698d067](https://github.com/huxint/lyren/commit/698d06743eef26d9e3b36c17e87ba098bc413457))

## [0.1.5](https://github.com/huxint/lyren/compare/v0.1.4...v0.1.5) (2026-12-11)


### Features

* **ui,gfx:** optimize stage backdrop, refine transitions and immersive view, and add acoustic platform logos ([2a74383](https://github.com/huxint/lyren/commit/2a74383819625881e38a0e8213d2ddf800c9694f))
* **ui:** polish immersive stage, fix play-mode feedback, and drop mini player ([0106d9c](https://github.com/huxint/lyren/commit/0106d9c92130087d38226a879183768da60aeadf)), closes [#28](https://github.com/huxint/lyren/issues/28)

## [0.1.4](https://github.com/huxint/lyren/compare/v0.1.3...v0.1.4) (2026-12-10)


### Features

* **ui:** allow dragging mini player across multiple monitors ([19dd50a](https://github.com/huxint/lyren/commit/19dd50a6812490be4e9c57b7c1442734e7736261))


### Bug Fixes

* **ui:** keep mini player always on top and remove unpin toggle ([2e546c4](https://github.com/huxint/lyren/commit/2e546c4d44e902e91b1c76c278cb7a98f11310e7)), closes [#26](https://github.com/huxint/lyren/issues/26)

## [0.1.3](https://github.com/huxint/lyren/compare/v0.1.2...v0.1.3) (2026-12-10)


### ⚠ BREAKING CHANGES

* **store:** normalize SQLite listening history into `listen_tracks` and `listen_events` (remove old `~/.local/state/lyren/lyren.db` when upgrading from 0.1.2)


### Features

* **app:** pin mini player on top with snapping and add update checks ([c7bcc42](https://github.com/huxint/lyren/commit/c7bcc42fa34e4112ea6b476f5a2d4843381dd464)), closes [#24](https://github.com/huxint/lyren/issues/24) [#23](https://github.com/huxint/lyren/issues/23)


### Bug Fixes

* harden runtime, audio, session, and parser invariants, prevent first-click playlist blank flash, and seamlessly join contiguous selected lyric lines ([ee1762b](https://github.com/huxint/lyren/commit/ee1762bd0b2e5624b0051bb9f86c3ce0ae2dbbaf))


### Performance

* optimize SQLite history and playlists, SIMD WSOLA tempo, single-pass matcher, shader fast paths, and VRAM/RAM footprint ([ee1762b](https://github.com/huxint/lyren/commit/ee1762bd0b2e5624b0051bb9f86c3ce0ae2dbbaf))

## [0.1.2](https://github.com/huxint/lyren/compare/v0.1.1...v0.1.2) (2026-12-09)


### Features

* **app:** add 3-band reactive meters, seek-preview spring, and queue undo ([5d3e59d](https://github.com/huxint/lyren/commit/5d3e59d1cee64cb5e0c6e6388baf08b68c4a1b7d))
* **app:** add omni-search quick jump, cover morph, and sticky detail bar ([77c044d](https://github.com/huxint/lyren/commit/77c044dc4d2f820e78f98f246a84c4ea73e47158))
* **ui:** add balanced kinsoku wrap, scroll spring, and menu/dialog keyboard nav ([6287d47](https://github.com/huxint/lyren/commit/6287d4740d982a47598e0316f35f59f8b3cca30c))
* **ui:** add squircle SDF, gradient dithering, glyph gamma, and OKLab mixing ([fd14f73](https://github.com/huxint/lyren/commit/fd14f737f8a083197cf6ac481acb27792dcc032a))
* **ui:** smooth widget, overlay, theme, and layout transitions ([7c7ce43](https://github.com/huxint/lyren/commit/7c7ce43c0697bf09b5de3ce887f602666df56e19))
* **ui:** wire OKLab cover accents, balanced lyric wrap, live equalizers, and queue i18n ([8f0f976](https://github.com/huxint/lyren/commit/8f0f97633c743f93c5d57aa960f1fb7820e7e01b))


### Bug Fixes

* **ui:** fix interaction, layout, text/IME, and animation defects ([9f156fd](https://github.com/huxint/lyren/commit/9f156fdb20498f29f0adc3e9e56898b270ff3c76))
* **ui:** prevent header action clipping at narrow widths ([e6b125e](https://github.com/huxint/lyren/commit/e6b125ee03e29cd2b295b294f6577b5592019ce8))


### Performance

* optimize performance, memory footprint, and architecture across stack ([9dd419a](https://github.com/huxint/lyren/commit/9dd419aa7b8f3e5496d9dc2a0e4bdf1a2fe23d62))

## [0.1.1](https://github.com/huxint/lyren/compare/v0.1.0...v0.1.1) (2026-12-07)


### Features

* **media:** expand provider APIs, liked songs metadata, and fix API drift ([f4fab5a](https://github.com/huxint/lyren/commit/f4fab5a5bae3a301aa47aabfbafe2c2833924e19)), closes [#16](https://github.com/huxint/lyren/issues/16) [#17](https://github.com/huxint/lyren/issues/17) [#18](https://github.com/huxint/lyren/issues/18)
* **media:** fill missing capabilities across QQ, KuGou, Bodian, and Qishui ([78a1489](https://github.com/huxint/lyren/commit/78a1489a6ef8149793a99d97076ed0bd95be665a))


### Bug Fixes

* **packaging:** use the installed SVG for the launcher icon ([946a0c9](https://github.com/huxint/lyren/commit/946a0c9bbbdca062fbe96ba8e40fd2f453207187))

## 0.1.0 (2026-12-05)


### ⚠ BREAKING CHANGES

* remove legacy theme.font compat, dead Store/Provider APIs, and normalize Qishui quality
* **app:** split the shell into models and views, redesign player and profile

### Features

* add languages, compact desktop lyrics and QQ discovery ([d270b37](https://github.com/huxint/lyren/commit/d270b37a07bdc2a78b236dba6339abf1949718eb))
* **app:** add gapless playback, lyric romanization, local playlists, Wayland tray/CLI, and local library ([#5](https://github.com/huxint/lyren/issues/5)) ([66123da](https://github.com/huxint/lyren/commit/66123da09a37339e325c182105193e9efc48ca17))
* **app:** add share URL deep links, multi-artist navigation, aggregated search, and source fallback ([70675e3](https://github.com/huxint/lyren/commit/70675e3fdb8c8e3edd4a3ac687c18e4071bfaa26))
* **app:** add shortcuts, queue & list tools, lyric/audio actions, cache and background close ([a00418b](https://github.com/huxint/lyren/commit/a00418bf49d8e145226e594f78e33db00f5b7d6f))
* **app:** add SQLite store, dynamic provider registry, search suggestions, listening stats, and offline pinning ([d2c18c1](https://github.com/huxint/lyren/commit/d2c18c1662414120e45c5c9d637493cde8660a7c))
* **app:** cache route pages with background SWR and HiDPI cover budget ([ea46757](https://github.com/huxint/lyren/commit/ea467571ad96c396aeed5c3651322c8bf0dcc7bf))
* **app:** harden runtime, optimize media and staging, and redesign Qishui connection ([424740a](https://github.com/huxint/lyren/commit/424740ab9bb68402f1afed23602f873452ed7c5b))
* **app:** polish UI motion and rendering, harden audio, image and session runtime ([a8b2b67](https://github.com/huxint/lyren/commit/a8b2b67dc9a52cb90eb3074221f5e7f199b7fbab))
* **app:** redesign listening stats, refine search and queue UI, and add HTTP image fallback ([54d30d6](https://github.com/huxint/lyren/commit/54d30d6f77df9cd60d314b32792277b137533ad5))
* **app:** refine profiles and playback ([46d53b3](https://github.com/huxint/lyren/commit/46d53b392d21ad4d0c948fc919ab548032695ce8))
* **app:** refine UI views, add forward history, and harden playback and sessions ([3baa603](https://github.com/huxint/lyren/commit/3baa603b2efc8de0b4479d3d2fa9f5a15a0d623a))
* **audio:** add decoding and PipeWire playback ([d0ac8cd](https://github.com/huxint/lyren/commit/d0ac8cdb0777f951f06a7411d921825103411feb))
* **audio:** expand playback controls, codecs, and local library scanning ([66cdcf8](https://github.com/huxint/lyren/commit/66cdcf8d9f909cf3352a1e92275311e8753146e5))
* **comments:** add posting and deletion for both services ([fe6d3ff](https://github.com/huxint/lyren/commit/fe6d3ffaa72429ff8c55766053ed74930935e872))
* **comments:** redesign the panel and display image attachments ([f23bed0](https://github.com/huxint/lyren/commit/f23bed057f4663ac2ed24d487c8a894eb4ffa393))
* **desktop:** add mini player and streamline desktop controls ([#14](https://github.com/huxint/lyren/issues/14)) ([a0d7135](https://github.com/huxint/lyren/commit/a0d71352bd7ce13533efed150e59a496e44bf648))
* **media:** add platform selection, library views and multi-platform search ([b4774ec](https://github.com/huxint/lyren/commit/b4774ec9239c9741ffa2ecad3b809bc69ab35464))
* **media:** expand KuGou playlists, NetEase playlist details, and QQ profiles ([09256e2](https://github.com/huxint/lyren/commit/09256e2e3c5894611b470c4b3abb94e150048b97))
* **media:** integrate Qishui, Kugou and Bodian ([2308711](https://github.com/huxint/lyren/commit/230871155bacde3160878c49eafc942c8a7cf968))
* **media:** separate platform search and extend NetEase features ([8d574c8](https://github.com/huxint/lyren/commit/8d574c88eacef8b6da6f269b20b42bc0b9c208bb))
* **ncm:** add authentication, playback and lyrics ([95b21a6](https://github.com/huxint/lyren/commit/95b21a696748f694336c8d6909726bf8e76c9142))
* **ncm:** add library features and desktop controls ([9774238](https://github.com/huxint/lyren/commit/97742380925194b26d39e47eb22742614b6bea28))
* **platform:** add Wayland windowing, Vulkan rendering and configuration ([f0ec02e](https://github.com/huxint/lyren/commit/f0ec02e3bd12769d54fcbb9b9724c2b31fc3c99a))
* **playlists:** confirm writes and add batch song editing ([4475bcd](https://github.com/huxint/lyren/commit/4475bcd68a3427d7e469efb3e5c25622d1016e38))
* **qq:** add comment replies and likes ([32141d7](https://github.com/huxint/lyren/commit/32141d7c78c411e6c15ead79cceb92bb425b017e))
* **qq:** add music integration and the shared library ([4f22999](https://github.com/huxint/lyren/commit/4f229990034bdaed44c5ee11ebacebf6b2c011ee))
* **qq:** expand discovery and library controls ([f107356](https://github.com/huxint/lyren/commit/f1073567cde978e0d096430b68cb51af136fb51f))
* **social:** add listener profiles, follows and posts ([63c1966](https://github.com/huxint/lyren/commit/63c19665abf61221555526331891e23f700db2a6))
* **ui:** add color schemes and per-role font selection ([e548a62](https://github.com/huxint/lyren/commit/e548a62a972fef5d48fce5498744b3e8b271c3a1)), closes [#8](https://github.com/huxint/lyren/issues/8) [#9](https://github.com/huxint/lyren/issues/9)
* **ui:** add components and application navigation ([0acc785](https://github.com/huxint/lyren/commit/0acc78532cc11fef26788928b020c89c6f6fb36c))
* **ui:** add fullscreen playback and lyric card sharing ([de24f99](https://github.com/huxint/lyren/commit/de24f9910eee1258237541b5cb27bf041fead773))
* **ui:** add morphing sticky headers, remove card borders and shadows, and shimmer loading covers ([e12bb66](https://github.com/huxint/lyren/commit/e12bb66b153810d863d9a1dd267e9e9c1be015b8))
* **ui:** animate playback transitions and lyric timing ([61b1f55](https://github.com/huxint/lyren/commit/61b1f551fe17ee67c72709af2095093e9195d60c))
* **ui:** centralize platform switching in the title bar ([36ca1a5](https://github.com/huxint/lyren/commit/36ca1a5974ef079e3d79d4b7da217fdd52ad0ebb))
* **ui:** make progress bar appearance configurable ([b3cbbcd](https://github.com/huxint/lyren/commit/b3cbbcd9a48c3db763165fe180843ee1506ba66c))
* **ui:** redesign comments panel with docked composer, remove accent bars, and fix profile corner clipping ([ba3d548](https://github.com/huxint/lyren/commit/ba3d54864a3dade9527c565ec8d07a9edb64823d))
* **ui:** redesign font picker with live preview and precache stage covers ([1e35120](https://github.com/huxint/lyren/commit/1e351203757634f2d5aaf43e7cd9a54bc473ec76))
* **ui:** redesign icon set with rounded acoustic glyphs and stabilize profile studio rail ([5dd5428](https://github.com/huxint/lyren/commit/5dd5428371269f15c1c4f205a115a8f972599aaa))
* **ui:** redesign list header layout and auto-size notes modal ([147d389](https://github.com/huxint/lyren/commit/147d3890054c101902ac777623bf85d4256d39a5))
* **ui:** redesign playback progress rendering ([3af7e8d](https://github.com/huxint/lyren/commit/3af7e8de7ade64b12dee2184fa09b4d1d4268b69))
* **ui:** redesign profile header layout and harden visit interaction state ([c41e307](https://github.com/huxint/lyren/commit/c41e307a89eae2c4445fa96222a403b9e200c640))
* **ui:** redesign profile timeline with sticky year rail and monochrome home hero cards ([677e0c1](https://github.com/huxint/lyren/commit/677e0c1cef5749917bf1ea11532bd7c3484eed13))
* **ui:** refine desktop lyrics settings, floating options, and island controls ([#7](https://github.com/huxint/lyren/issues/7)) ([629824a](https://github.com/huxint/lyren/commit/629824a94c09778a211d070eab92ef13cbc959de))
* **ui:** refine settings, desktop lyrics and playback views ([3b821ca](https://github.com/huxint/lyren/commit/3b821ca5c468052d9bf1e7373eda3c85b63a9ede))


### Bug Fixes

* **app,providers,sys:** fix Browser/Social/Dialogs/Creds/Pins bugs and bound growing model caches ([3144a3a](https://github.com/huxint/lyren/commit/3144a3a7ee0d4a1582641b313fb45a350709d4e9))
* **app:** harden staging, audio cache, and Qishui identity overrides, and expand tests ([34a1820](https://github.com/huxint/lyren/commit/34a18204b8583b9eb07c72c73ebeb3530d8e0e08))
* **app:** preserve sessions and playback state across async requests ([e49baca](https://github.com/huxint/lyren/commit/e49bacab970c6fa5797a94b0b503f1c1ff00ba0b))
* **app:** preserve sign-ins and keep playback caches responsive ([72dd35a](https://github.com/huxint/lyren/commit/72dd35a0fe901ea990e24ed3d27bf70ffe62474d))
* **audio,view,ui:** fix Output timing seqlock data race, Pages refresh UAF, and narrow-window std::clamp UB ([122d913](https://github.com/huxint/lyren/commit/122d913d04fe5c34f8b85d0efb44d52c9baa80eb))
* **audio:** fix Output base_/queued races, underrun clicks, CacheWriter UAF, and decoder edge cases ([f7288f0](https://github.com/huxint/lyren/commit/f7288f0fbccb02cab52631cb914457cb9855b7cc))
* **audio:** tolerate trailing data after the last FLAC sample ([3ddfeb4](https://github.com/huxint/lyren/commit/3ddfeb400a194ca3166ea11d9664e5cd9e68e868))
* **browser:** own catalog warm-up tasks ([31491c5](https://github.com/huxint/lyren/commit/31491c5bfe18bc7f3ca1ec22f387d1ea7f9973c1))
* **comments:** stabilize likes and group provider features ([e47e400](https://github.com/huxint/lyren/commit/e47e400f7dcca75f211c094c5cb9e3db7e4a1367))
* **local:** omit unsupported library capability on LocalProvider ([c754825](https://github.com/huxint/lyren/commit/c754825763439c9d3eae6880b3c13dee178e51bd))
* **lyrics:** coordinate compact lyric expansion animations ([8b84f8a](https://github.com/huxint/lyren/commit/8b84f8a2a20157bbb3718d0412cd5bb45ccfb2fd))
* **lyrics:** eliminate track-switch lyric flash and clean up i18n copy and tests ([ca9bdcf](https://github.com/huxint/lyren/commit/ca9bdcff504387210aa1ead07a8324667d70562b))
* **lyrics:** handle desktop surface teardown ([7eca236](https://github.com/huxint/lyren/commit/7eca2363b03a3801c92195d45d4764ae30f6c556))
* **lyrics:** preserve artist text in desktop previews ([fc4cd5e](https://github.com/huxint/lyren/commit/fc4cd5ee08b43e13d7f34f0984823c6fb460bf78))
* **lyrics:** refine two-line desktop lyrics and transitions ([c412546](https://github.com/huxint/lyren/commit/c41254679863d8cf1d13fc2253d00738bac5efa1))
* **lyrics:** smooth motion through pauses and sustained notes ([f1a4401](https://github.com/huxint/lyren/commit/f1a44016a8642fe6d0b06400428f938c8b6b7667))
* **lyrics:** stabilize dragging and playback interactions ([0c97405](https://github.com/huxint/lyren/commit/0c9740592d765cee1118db70273072d4035f9487))
* **media:** correct session renewal, preferences and playback reports ([43929b8](https://github.com/huxint/lyren/commit/43929b84befcdecd9bfbb69e9fb67b974969bab5))
* **media:** register Kugou devices and handle empty Bodian collections ([70b645d](https://github.com/huxint/lyren/commit/70b645dc0f99bdbf81b337644c19989cebb7fd76))
* **ncm:** restore upstream lyric timing for all recordings ([fe1535a](https://github.com/huxint/lyren/commit/fe1535a33a27bd53b443d8a147d77d69bb64922c))
* **net:** distinguish HTTP 206 transport errors from invalid byte ranges ([5d8b2ad](https://github.com/huxint/lyren/commit/5d8b2ad0f2939438dd138f967ce1bd0c2b3e1488))
* **qq:** correct lyric offsets for preview clips ([85efcc2](https://github.com/huxint/lyren/commit/85efcc2668ba90d41106e8c65f3baa70fcbd84e7))
* **qq:** correct QR authentication and add formatting hooks ([3092db3](https://github.com/huxint/lyren/commit/3092db3a2e3a64979f9af83d6dddce028fddd595))
* **qq:** preserve login cookie scopes and load playlists ([c3a6cb3](https://github.com/huxint/lyren/commit/c3a6cb30a8ae4f6f353c232a16e1f02e3cf266a3))
* **qq:** repair playlist covers, library schemas, and CDN/retry handling ([60bc9d9](https://github.com/huxint/lyren/commit/60bc9d9a039af39aac13b3b05e60b68c1827f155))
* **qq:** request UTF-8 responses for library writes ([050fa4e](https://github.com/huxint/lyren/commit/050fa4e99fe6714abb7eadac299ccd0f26e9e3e5))
* **qq:** use DoSearchForQQMusicMobile to avoid search 2001 login wall ([c0cdf1f](https://github.com/huxint/lyren/commit/c0cdf1f690190750c0b3cfd64e7542d729517a8d))
* synchronize lyrics, toggle comments, and bound playback skips ([7065049](https://github.com/huxint/lyren/commit/706504933020c44984f6f689901b1fd6c7afcb5c)), closes [#1](https://github.com/huxint/lyren/issues/1) [#2](https://github.com/huxint/lyren/issues/2) [#3](https://github.com/huxint/lyren/issues/3)
* **ui:** clear stale track highlights when playback advances or ends ([a7b1624](https://github.com/huxint/lyren/commit/a7b1624c0e11118f95268379104853e23c18e210))
* **ui:** correct settings reflow and decode WebP covers ([7ce49df](https://github.com/huxint/lyren/commit/7ce49dfd3367d2035850fdb948e3c14ebc381c14))
* **ui:** eliminate spring ULP deadlock and idle/offscreen perpetual animations ([bf4f13b](https://github.com/huxint/lyren/commit/bf4f13b2a60c6d9b61feb749964d4ae7c40d40ab))
* **ui:** make settings responsive and refine comment controls ([57e001c](https://github.com/huxint/lyren/commit/57e001c2d903d4db360425df3bae4bba93521f6a))
* **ui:** restore the 200 ms lyric highlight lead ([f653547](https://github.com/huxint/lyren/commit/f653547b33669da097089c4231d48595394fde12))
* **ui:** use hover underline instead of pill fill on stage audio info ([7611794](https://github.com/huxint/lyren/commit/76117940cbdbd34f312c23af9d7ceaf1241c9fdc))


### Performance

* **app:** optimize picker culling, cover prefetch, state saves, and timeline polish ([5ab4b7d](https://github.com/huxint/lyren/commit/5ab4b7d22e09b5ed4bb00afc440bdf8435c5f733))
* **audio:** fuse EqProcessor cascade, optimize Tempo WSOLA to O(rate), and speed up decoders ([425ef36](https://github.com/huxint/lyren/commit/425ef36746009d754c21d92b0c58bac47ea0c377))
* **audio:** make Output timing lock-free, avoid UI-thread join in Player, and free idle buffers ([d388e5e](https://github.com/huxint/lyren/commit/d388e5e9dd036fc7c88f0007c39f9d7748d71ba9))
* **crypto,view:** cache RSA keys, unify CSPRNG helpers, and reuse wrap scratch in CommentsView/PostFeed ([7e0f075](https://github.com/huxint/lyren/commit/7e0f0758968c03e773731e45c885344b2839d54a))
* **gfx:** add Vulkan memory suballocator, staging pool, batched barriers, and RAII targets ([e551558](https://github.com/huxint/lyren/commit/e551558c7981eb6d175d8fe60eb49191359c5bce))
* **local,audio,view:** offload LocalProvider I/O, font scan, and audio cache usage off UI thread ([3b04d88](https://github.com/huxint/lyren/commit/3b04d888a09451191b03c2863d27e7f67f35c09e))
* **media:** streamline song matching and lyric and share link parsing ([dff2dfc](https://github.com/huxint/lyren/commit/dff2dfc2d512589e8f3a6c7eec8d0a8442455904))
* **net,qq,media:** pool libcurl handles, raise stream buffer, table-driven QRC 3DES, and trim Track/Lyrics allocs ([adf8f90](https://github.com/huxint/lyren/commit/adf8f905269e769eec1f99de1ca006f5458a942f))
* optimize caches and bound background image loading ([ebfae76](https://github.com/huxint/lyren/commit/ebfae76961dd96edaa93e008e24af6ffd12fae82))
* optimize data layouts, test dependencies and loading animations ([3be6fb6](https://github.com/huxint/lyren/commit/3be6fb6d218ffda3ad8481c19f49fa63431df8f7))
* **playback:** parallelize lyric fallback and add adjacent track peeking ([3501cbb](https://github.com/huxint/lyren/commit/3501cbb0ada4a58a383b7d768ec2ad939cf8b283))
* reduce idle wakeups and bound cover cache memory ([90e834e](https://github.com/huxint/lyren/commit/90e834ede176f6fddc5a38b4ea9af8b5d8a4c8e9))
* reduce memory use and work in playback, rendering, and library scans ([986c501](https://github.com/huxint/lyren/commit/986c501617a588182157724caf8fd7e8959ed9fc))
* **sys,store,state:** async state writes, cached search/paths, fast stats/pin batches, and async sd-bus matches ([c8c47df](https://github.com/huxint/lyren/commit/c8c47df5dd6337bdb71f1ae9ef3fb051fd788afc))
* **ui,shaders,core:** add CPU/vertex clip culling, sparse resting animations, large-glyph cap, and flat maps ([5d4ad9f](https://github.com/huxint/lyren/commit/5d4ad9fb1b75ef0065cffcf537856e2ecc53754f))
* **ui,view:** eliminate per-frame hot-path allocations, O(N) track hashing, and redundant redraws ([828d97a](https://github.com/huxint/lyren/commit/828d97a21579546917882e539436bca58748463d))


### Refactoring

* **app:** split shell modules and simplify provider contracts ([4b2d1e3](https://github.com/huxint/lyren/commit/4b2d1e33c8286e0639a21af82722fb022aca8389))
* **app:** split the shell into models and views, redesign player and profile ([2b064be](https://github.com/huxint/lyren/commit/2b064be74087ebd64bf6fc83c2cbd32223103047))
* **app:** streamline async models, providers, and desktop rendering ([3343368](https://github.com/huxint/lyren/commit/3343368a9945966c98e3dc29c4dd7327abc68a80))
* **audio:** return Result from open_decoder, use std::variant for Player::Cmd, and add C++26 contracts ([9473cc0](https://github.com/huxint/lyren/commit/9473cc098733669abdb5ec22fb88760de9bf1932))
* compose async results and simplify Vulkan initialization ([085f85c](https://github.com/huxint/lyren/commit/085f85c540faa3599274dde57b8092aa2fc2c5b3))
* **media:** remove manual local LRC override ([e685d7d](https://github.com/huxint/lyren/commit/e685d7d7b68b2145e633dcb3f3eef2dd70e7b475))
* **media:** separate contracts and centralize shared logic ([9ffaf0c](https://github.com/huxint/lyren/commit/9ffaf0c81c5920a0d5a673077cc5dc203eecadfd))
* remove legacy theme.font compat, dead Store/Provider APIs, and normalize Qishui quality ([12a4aec](https://github.com/huxint/lyren/commit/12a4aec83fca8e0cfea01cdacab0f7f831e222ee))
* remove unused state and simplify JSON encoding ([06ea1dd](https://github.com/huxint/lyren/commit/06ea1dd3901393d70bc40d8fa62afcb1c14e3b9e))
* **settings:** simplify settings and window configuration ([6621f47](https://github.com/huxint/lyren/commit/6621f477152a625a3f14f0584d58bae775ba0529))
* simplify parsing and format source files ([e27ad9d](https://github.com/huxint/lyren/commit/e27ad9dbbbfeec0787d553b5273c7e8c5e6653c1))
* simplify string formatting and reuse buffers ([f6659c8](https://github.com/huxint/lyren/commit/f6659c892825bac3f49e700df1f72564ed6df255))
* **sys:** wrap sd_bus_slot in RAII SdBusSlot with std::out_ptr and std::array ([e458690](https://github.com/huxint/lyren/commit/e4586906058620cd752cbc7c0790bb3119fd96ad))
* **ui:** refine player bar spacing and stage rolling sleep countdown ([#6](https://github.com/huxint/lyren/issues/6)) ([1f0359f](https://github.com/huxint/lyren/commit/1f0359f8ad6ff44f8a7eb80cb184cdcfb04266b5))
* **ui:** reuse digit width in countdown roller and inline player bar divider ([0b7ffb4](https://github.com/huxint/lyren/commit/0b7ffb46444c7f22c97ce139bcb915fcded40b84))
* **ui:** share and document the lyric highlight lead ([843e967](https://github.com/huxint/lyren/commit/843e9673ab6fdce988a89d2f73c908b22b319e62))
