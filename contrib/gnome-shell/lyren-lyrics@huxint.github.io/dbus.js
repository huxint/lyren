import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

const LYREN_BUS = 'org.mpris.MediaPlayer2.lyren';
const LYREN_PATH = '/org/mpris/MediaPlayer2';
const PLAYER_IFACE = 'org.mpris.MediaPlayer2.Player';
const PRESENTER_BUS = 'lyren.LyricsPresenter';

const LYRICS_XML = `
<node>
  <interface name="lyren.Lyrics">
    <method name="SetEnabled"><arg type="b" direction="in" name="enabled"/></method>
    <method name="SetMode"><arg type="s" direction="in" name="mode"/></method>
    <method name="CycleAux"/>
    <method name="ToggleLike"/>
    <method name="AdjustOffset"><arg type="i" direction="in" name="delta_ms"/></method>
    <method name="ShowWindow"/>
    <property name="Enabled" type="b" access="read"/>
    <property name="Mode" type="s" access="read"/>
    <property name="Aux" type="s" access="read"/>
    <property name="Title" type="s" access="read"/>
    <property name="Artist" type="s" access="read"/>
    <property name="Duration" type="x" access="read"/>
    <property name="Liked" type="b" access="read"/>
    <property name="CanLike" type="b" access="read"/>
    <property name="Loading" type="b" access="read"/>
    <property name="OffsetMs" type="i" access="read"/>
    <property name="Lines" type="a(xsssa(uuuu))" access="read"/>
    <property name="Style" type="a{sv}" access="read"/>
    <property name="Clock" type="(bxdx)" access="read"/>
  </interface>
</node>`;

const PLAYER_XML = `
<node>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="PlayPause"/>
    <method name="Next"/>
    <method name="Previous"/>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Volume" type="d" access="readwrite"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
  </interface>
</node>`;

const LyricsProxy = Gio.DBusProxy.makeProxyWrapper(LYRICS_XML);
const PlayerProxy = Gio.DBusProxy.makeProxyWrapper(PLAYER_XML);

const LYRICS_SCALARS = [
    ['Enabled', 'enabled', Boolean, false],
    ['Mode', 'mode', String, 'floating'],
    ['Aux', 'aux', String, 'none'],
    ['Title', 'title', String, ''],
    ['Artist', 'artist', String, ''],
    ['Duration', 'durationUs', Number, 0],
    ['Liked', 'liked', Boolean, false],
    ['CanLike', 'canLike', Boolean, false],
    ['Loading', 'loading', Boolean, false],
    ['OffsetMs', 'offsetMs', Number, 0],
];

const PLAYER_SCALARS = [
    ['PlaybackStatus', 'playbackStatus', String, 'Stopped'],
    ['Volume', 'volume', Number, 0.7],
    ['CanGoNext', 'canNext', Boolean, false],
    ['CanGoPrevious', 'canPrev', Boolean, false],
];

function defaultStyle() {
    return {
        lines: 2,
        align: 'center',
        fontSize: 30,
        fontFamily: '',
        sungColor: '#8aa4ffff',
        textColor: '#ffffffff',
        outlineColor: '#000000a0',
        accentColor: '#8aa4ffff',
        opacity: 1.0,
        autoHide: false,
        islandProgress: true,
        islandTranslation: false,
    };
}

function defaultState() {
    return {
        connected: false,
        enabled: false,
        mode: 'floating',
        aux: 'none',
        title: '',
        artist: '',
        durationUs: 0,
        liked: false,
        canLike: false,
        loading: false,
        offsetMs: 0,
        hasTranslation: false,
        hasRomanization: false,
        lines: [],
        style: defaultStyle(),
        clock: {advancing: false, positionUs: 0, rate: 1.0, monotonicUs: 0},
        playbackStatus: 'Stopped',
        volume: 0.7,
        canNext: false,
        canPrev: false,
    };
}

function unpackLines(variant) {
    if (!variant) {
        return {lines: [], hasTranslation: false, hasRomanization: false};
    }
    const raw = variant.deepUnpack();
    let hasTranslation = false;
    let hasRomanization = false;
    const lines = raw.map(([timeMs, text, translation, romanization, words]) => {
        if (translation) {
            hasTranslation = true;
        }
        if (romanization) {
            hasRomanization = true;
        }
        return {
            time: Number(timeMs) / 1000.0,
            text: text || '',
            translation: translation || '',
            romanization: romanization || '',
            words: (words || []).map(([startMs, durationMs, from, to]) => ({
                startMs: Number(startMs),
                durationMs: Number(durationMs),
                from: Number(from),
                to: Number(to),
            })),
        };
    });
    return {lines, hasTranslation, hasRomanization};
}

function unpackStyle(variant) {
    const out = defaultStyle();
    if (!variant) {
        return out;
    }
    const dict = variant.deepUnpack();
    const get = (k, def) => (k in dict ? dict[k].deepUnpack() : def);
    out.lines = Number(get('lines', out.lines));
    out.align = String(get('align', out.align));
    out.fontSize = Number(get('font_size', out.fontSize));
    out.fontFamily = String(get('font_family', out.fontFamily));
    out.sungColor = String(get('sung_color', out.sungColor));
    out.textColor = String(get('text_color', out.textColor));
    out.outlineColor = String(get('outline_color', out.outlineColor));
    out.accentColor = String(get('accent_color', out.accentColor));
    out.opacity = Number(get('opacity', out.opacity));
    out.autoHide = Boolean(get('auto_hide', out.autoHide));
    out.islandProgress = Boolean(get('island_progress', out.islandProgress));
    out.islandTranslation = Boolean(get('island_translation', out.islandTranslation));
    return out;
}

function unpackClock(variant) {
    if (!variant) {
        return {advancing: false, positionUs: 0, rate: 1.0, monotonicUs: GLib.get_monotonic_time()};
    }
    const [advancing, positionUs, rate, monotonicUs] = variant.deepUnpack();
    return {
        advancing: Boolean(advancing),
        positionUs: Number(positionUs),
        rate: Number(rate) || 1.0,
        monotonicUs: Number(monotonicUs) || GLib.get_monotonic_time(),
    };
}

export class LyricsClient {
    constructor(onChange) {
        this._onChange = onChange;
        this._destroyed = false;
        this._gen = 0;
        this._state = defaultState();
        this._lyricsProxy = null;
        this._playerProxy = null;
        this._lyricsPropId = 0;
        this._playerPropId = 0;

        this._ownerId = Gio.bus_own_name(
            Gio.BusType.SESSION,
            PRESENTER_BUS,
            Gio.BusNameOwnerFlags.NONE,
            null,
            null,
            null
        );

        this._watchId = Gio.bus_watch_name(
            Gio.BusType.SESSION,
            LYREN_BUS,
            Gio.BusNameWatcherFlags.NONE,
            () => this._connect(),
            () => this._disconnect()
        );
    }

    get state() {
        return this._state;
    }

    _emit() {
        if (!this._destroyed && this._onChange) {
            this._onChange(this._state);
        }
    }

    _connect() {
        this._disconnect(false);
        const gen = ++this._gen;

        new LyricsProxy(
            Gio.DBus.session,
            LYREN_BUS,
            LYREN_PATH,
            (proxy, error) => {
                if (this._destroyed || gen !== this._gen || error || !proxy) {
                    return;
                }
                this._lyricsProxy = proxy;
                this._lyricsPropId = proxy.connect('g-properties-changed', (_p, changed) => {
                    this._readLyricsProps(changed ? Object.keys(changed.deepUnpack()) : null);
                    this._emit();
                });
                this._readLyricsProps(null);
                this._state.connected = true;
                this._emit();
            }
        );

        new PlayerProxy(
            Gio.DBus.session,
            LYREN_BUS,
            LYREN_PATH,
            (proxy, error) => {
                if (this._destroyed || gen !== this._gen || error || !proxy) {
                    return;
                }
                this._playerProxy = proxy;
                this._playerPropId = proxy.connect('g-properties-changed', () => {
                    this._readPlayerProps();
                    this._emit();
                });
                this._readPlayerProps();
                if (this._state.connected) {
                    this._emit();
                }
            }
        );
    }

    _readScalars(proxy, table, keys = null) {
        for (const [propName, field, cast, fallback] of table) {
            if (!keys || keys.includes(propName)) {
                this._state[field] = cast(proxy.get_cached_property(propName)?.deepUnpack() ?? fallback);
            }
        }
    }

    _readLyricsProps(keys) {
        const p = this._lyricsProxy;
        if (!p) {
            return;
        }
        this._readScalars(p, LYRICS_SCALARS, keys);
        const want = name => !keys || keys.includes(name);
        if (want('Lines')) {
            const parsed = unpackLines(p.get_cached_property('Lines'));
            this._state.lines = parsed.lines;
            this._state.hasTranslation = parsed.hasTranslation;
            this._state.hasRomanization = parsed.hasRomanization;
        }
        if (want('Style')) {
            this._state.style = unpackStyle(p.get_cached_property('Style'));
        }
        if (want('Clock')) {
            this._state.clock = unpackClock(p.get_cached_property('Clock'));
        }
    }

    _readPlayerProps() {
        if (this._playerProxy) {
            this._readScalars(this._playerProxy, PLAYER_SCALARS);
        }
    }

    _disconnect(notify = true) {
        ++this._gen;
        if (this._lyricsProxy && this._lyricsPropId) {
            this._lyricsProxy.disconnect(this._lyricsPropId);
        }
        if (this._playerProxy && this._playerPropId) {
            this._playerProxy.disconnect(this._playerPropId);
        }
        this._lyricsProxy = null;
        this._playerProxy = null;
        this._lyricsPropId = 0;
        this._playerPropId = 0;
        this._state = defaultState();
        if (notify) {
            this._emit();
        }
    }

    _callLyrics(method, params = null) {
        if (this._lyricsProxy) {
            this._lyricsProxy.call(method, params, Gio.DBusCallFlags.NONE, -1, null, null);
        }
    }

    _callPlayer(method) {
        if (this._playerProxy) {
            this._playerProxy.call(method, null, Gio.DBusCallFlags.NONE, -1, null, null);
        }
    }

    setEnabled(enabled) {
        this._callLyrics('SetEnabled', new GLib.Variant('(b)', [Boolean(enabled)]));
    }

    setMode(mode) {
        this._callLyrics('SetMode', new GLib.Variant('(s)', [String(mode)]));
    }

    cycleAux() {
        this._callLyrics('CycleAux');
    }

    toggleLike() {
        this._callLyrics('ToggleLike');
    }

    adjustOffset(deltaMs) {
        this._callLyrics('AdjustOffset', new GLib.Variant('(i)', [Math.trunc(deltaMs)]));
    }

    showWindow() {
        this._callLyrics('ShowWindow');
    }

    playPause() {
        this._callPlayer('PlayPause');
    }

    next() {
        this._callPlayer('Next');
    }

    previous() {
        this._callPlayer('Previous');
    }

    adjustVolume(delta) {
        if (!this._playerProxy) {
            return;
        }
        const next = Math.max(0.0, Math.min(1.0, this._state.volume + delta));
        if (Math.abs(next - this._state.volume) < 1e-4) {
            return;
        }
        this._state.volume = next;
        Gio.DBus.session.call(
            LYREN_BUS,
            LYREN_PATH,
            'org.freedesktop.DBus.Properties',
            'Set',
            new GLib.Variant('(ssv)', [PLAYER_IFACE, 'Volume', new GLib.Variant('d', next)]),
            null,
            Gio.DBusCallFlags.NONE,
            -1,
            null,
            null
        );
    }

    destroy() {
        this._destroyed = true;
        this._disconnect(false);
        if (this._watchId) {
            Gio.bus_unwatch_name(this._watchId);
            this._watchId = 0;
        }
        if (this._ownerId) {
            Gio.bus_unown_name(this._ownerId);
            this._ownerId = 0;
        }
    }
}
