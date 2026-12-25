import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Pango from 'gi://Pango';
import PangoCairo from 'gi://PangoCairo';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

import {
    LYRIC_LEAD_SEC,
    computeLyricSeconds,
    computeSongSeconds,
    formatOffset,
    lyricAt,
    parseColor,
    wordProgress,
} from './lyrics.js';
import {
    LyricScheduler,
    computeWipeX,
    drawTextLayout,
    getScaleFactor,
    handleVolumeScroll,
    makeFontDesc,
    paintArea,
} from './render.js';

const PILL_MIN_W = 120;
const PILL_MAX_W = 300;
const PILL_H = 28;

export class PanelLyrics {
    constructor(client) {
        this._client = client;
        this._state = client.state;
        this._visible = false;
        this._resizeIdleId = 0;
        this._indicator = null;
        this._canvas = null;
        this._scheduler = new LyricScheduler({
            leadSec: LYRIC_LEAD_SEC,
            onFrame: lineChanged => {
                if (!this._visible || !this._canvas) {
                    return;
                }
                if (lineChanged && this._indicator?.menu?.isOpen) {
                    this._syncPopup();
                }
                this._canvas.queue_repaint();
            },
        });
        this._themeContext = St.ThemeContext.get_for_stage(global.stage);
        this._scaleId = this._themeContext.connect('notify::scale-factor', () => {
            if (this._canvas) {
                this._canvas.height = Math.round(PILL_H * getScaleFactor());
                if (this._visible) {
                    this._canvas.queue_repaint();
                }
            }
        });
    }

    _cancelResize() {
        if (this._resizeIdleId) {
            GLib.source_remove(this._resizeIdleId);
            this._resizeIdleId = 0;
        }
    }

    _ensureIndicator() {
        if (this._indicator) {
            return;
        }
        const scale = getScaleFactor();
        const btn = new PanelMenu.Button(0.5, 'Lyren Lyrics', false);
        btn.add_style_class_name('lyren-panel-button');

        const canvas = new St.DrawingArea({
            width: Math.round(220 * scale),
            height: Math.round(PILL_H * scale),
            y_align: Clutter.ActorAlign.CENTER,
        });
        canvas.connect('repaint', area => this._repaint(area));
        btn.add_child(canvas);

        btn.connect('button-press-event', (_a, event) => {
            if (event.get_button() === Clutter.BUTTON_MIDDLE) {
                this._client.playPause();
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
        btn.connect('scroll-event', (_a, event) => handleVolumeScroll(event, this._client));

        this._buildMenu(btn.menu);
        btn.menu.connect('open-state-changed', (_m, open) => {
            if (open) {
                this._syncPopup();
            }
        });

        this._indicator = btn;
        this._canvas = canvas;
        Main.panel.addToStatusArea('lyren-lyrics', btn, 1, 'center');
    }

    _buildMenu(menu) {
        const item = new PopupMenu.PopupBaseMenuItem({reactive: false, can_focus: false});
        const box = new St.Widget({
            style_class: 'lyren-popup-box',
            layout_manager: new Clutter.BoxLayout({orientation: Clutter.Orientation.VERTICAL}),
        });

        const header = new St.Button({
            style_class: 'lyren-popup-header',
            x_expand: true,
        });
        const hdrBox = new St.Widget({
            layout_manager: new Clutter.BoxLayout({orientation: Clutter.Orientation.VERTICAL}),
            x_expand: true,
        });
        this._titleLbl = new St.Label({style_class: 'lyren-popup-title', text: 'Lyren'});
        this._titleLbl.clutter_text.ellipsize = Pango.EllipsizeMode.END;
        this._artistLbl = new St.Label({style_class: 'lyren-popup-artist', text: ''});
        this._artistLbl.clutter_text.ellipsize = Pango.EllipsizeMode.END;
        hdrBox.add_child(this._titleLbl);
        hdrBox.add_child(this._artistLbl);
        header.set_child(hdrBox);
        header.connect('clicked', () => {
            menu.close();
            this._client.showWindow();
        });
        box.add_child(header);

        this._lyricLbl = new St.Label({style_class: 'lyren-popup-lyric', text: ''});
        this._lyricLbl.clutter_text.line_wrap = true;
        this._lyricLbl.clutter_text.ellipsize = Pango.EllipsizeMode.NONE;
        box.add_child(this._lyricLbl);

        this._transLbl = new St.Label({style_class: 'lyren-popup-trans', text: '', visible: false});
        this._transLbl.clutter_text.line_wrap = true;
        this._transLbl.clutter_text.ellipsize = Pango.EllipsizeMode.NONE;
        box.add_child(this._transLbl);

        const controls = new St.BoxLayout({
            style_class: 'lyren-popup-controls',
            x_align: Clutter.ActorAlign.CENTER,
        });
        const makeBtn = (iconName, styleClass, onClick) => {
            const icon = new St.Icon({icon_name: iconName, icon_size: 16});
            const b = new St.Button({style_class: styleClass, child: icon});
            b.connect('clicked', onClick);
            return {btn: b, icon};
        };

        this._floatCtrl = makeBtn('go-bottom-symbolic', 'lyren-popup-btn', () => {
            menu.close();
            this._client.setMode('floating');
        });
        this._prevCtrl = makeBtn('media-skip-backward-symbolic', 'lyren-popup-btn', () => this._client.previous());
        this._playCtrl = makeBtn('media-playback-start-symbolic', 'lyren-popup-btn-primary', () => this._client.playPause());
        this._nextCtrl = makeBtn('media-skip-forward-symbolic', 'lyren-popup-btn', () => this._client.next());
        this._likeCtrl = makeBtn('emblem-favorite-symbolic', 'lyren-popup-btn', () => this._client.toggleLike());
        this._hideCtrl = makeBtn('window-close-symbolic', 'lyren-popup-btn', () => {
            menu.close();
            this._client.setEnabled(false);
        });

        for (const ctrl of [this._floatCtrl, this._prevCtrl, this._playCtrl, this._nextCtrl, this._likeCtrl, this._hideCtrl]) {
            controls.add_child(ctrl.btn);
        }
        box.add_child(controls);

        const offsetRow = new St.BoxLayout({
            style_class: 'lyren-popup-offset',
            x_align: Clutter.ActorAlign.CENTER,
        });
        const minusBtn = new St.Button({style_class: 'lyren-offset-btn', label: '-0.5s'});
        minusBtn.connect('clicked', () => this._client.adjustOffset(-500));
        this._offsetLbl = new St.Label({style_class: 'lyren-offset-label', text: '0.0s', y_align: Clutter.ActorAlign.CENTER});
        const plusBtn = new St.Button({style_class: 'lyren-offset-btn', label: '+0.5s'});
        plusBtn.connect('clicked', () => this._client.adjustOffset(500));
        offsetRow.add_child(minusBtn);
        offsetRow.add_child(this._offsetLbl);
        offsetRow.add_child(plusBtn);
        box.add_child(offsetRow);

        item.add_child(box);
        menu.addMenuItem(item);
    }

    _syncPopup() {
        if (!this._indicator) {
            return;
        }
        const s = this._state;
        const playing = s.playbackStatus === 'Playing';
        this._titleLbl.text = s.title || 'Lyren';
        this._artistLbl.text = s.artist || '';
        this._artistLbl.visible = Boolean(s.artist);

        const lyricSec = computeLyricSeconds(s.clock, s.offsetMs, GLib.get_monotonic_time()) + LYRIC_LEAD_SEC;
        const idx = lyricAt(s.lines, lyricSec);
        const line = idx >= 0 ? s.lines[idx] : null;
        this._lyricLbl.text = line ? line.text : (s.title || '');
        this._lyricLbl.visible = Boolean(this._lyricLbl.text);

        const showTrans = s.style.islandTranslation && line && Boolean(line.translation);
        this._transLbl.text = showTrans ? line.translation : '';
        this._transLbl.visible = Boolean(showTrans);

        this._playCtrl.icon.icon_name = playing ? 'media-playback-pause-symbolic' : 'media-playback-start-symbolic';
        this._prevCtrl.btn.reactive = s.canPrev;
        this._prevCtrl.btn.opacity = s.canPrev ? 255 : 96;
        this._nextCtrl.btn.reactive = s.canNext;
        this._nextCtrl.btn.opacity = s.canNext ? 255 : 96;
        this._likeCtrl.btn.visible = s.canLike;
        this._likeCtrl.btn.style_class = s.liked ? 'lyren-popup-btn liked' : 'lyren-popup-btn';
        this._offsetLbl.text = formatOffset(s.offsetMs);
    }

    update(state) {
        this._state = state;
        const show = state.connected && state.enabled && state.mode === 'island';
        this._visible = show;
        if (!show) {
            this._scheduler.stop();
            this._cancelResize();
            if (this._indicator) {
                this._indicator.visible = false;
            }
            return;
        }
        this._ensureIndicator();
        this._indicator.visible = true;
        this._syncPopup();
        this._canvas.queue_repaint();
        const maxIdle = state.style.islandProgress && state.durationUs > 0 ? 1000 : null;
        this._scheduler.schedule(this._canvas, state, true, maxIdle);
    }

    _repaint(area) {
        paintArea(area, (cr, lw, lh) => {
            const scale = getScaleFactor();
            const s = this._state;
            const nowUs = GLib.get_monotonic_time();
            const lyricSec = computeLyricSeconds(s.clock, s.offsetMs, nowUs) + LYRIC_LEAD_SEC;
            const idx = lyricAt(s.lines, lyricSec);
            const line = idx >= 0 ? s.lines[idx] : null;
            const text = line ? line.text : (s.title || 'Lyren');

            const layout = PangoCairo.create_layout(cr);
            layout.set_text(text, -1);
            layout.set_single_paragraph_mode(true);
            layout.set_font_description(makeFontDesc(s.style.fontFamily || '', 13.5 * scale, false));
            const [tw, th] = layout.get_pixel_size();

            const padX = Math.round(4 * scale);
            const minW = Math.round(PILL_MIN_W * scale);
            const maxW = Math.round(PILL_MAX_W * scale);
            const targetW = Math.max(minW, Math.min(maxW, Math.ceil(tw) + Math.round(12 * scale)));
            if (Math.abs(area.width - targetW) > Math.round(6 * scale) && !this._resizeIdleId) {
                this._resizeIdleId = GLib.idle_add(GLib.PRIORITY_DEFAULT_IDLE, () => {
                    this._resizeIdleId = 0;
                    if (this._canvas) {
                        this._canvas.width = targetW;
                    }
                    return GLib.SOURCE_REMOVE;
                });
            }

            const opacity = Math.max(0.2, Math.min(1.0, s.style.opacity ?? 1.0));
            const softEdge = 10 * scale;
            const progress = line ? wordProgress(line, lyricSec) : null;
            const wipeX = computeWipeX(layout, tw, progress, softEdge);

            // Slide horizontally along the sung position when a lyric is wider than the pill.
            const innerW = lw - padX * 2;
            let shift = 0;
            if (tw > innerW) {
                const overflow = tw - innerW;
                if (wipeX !== null) {
                    shift = Math.max(0, Math.min(overflow, wipeX - innerW * 0.6));
                } else {
                    layout.set_width(Math.round(innerW * Pango.SCALE));
                    layout.set_ellipsize(Pango.EllipsizeMode.END);
                }
            }

            cr.save();
            cr.rectangle(0, 0, lw, lh);
            cr.clip();

            const drawX = tw <= innerW ? Math.round((lw - tw) / 2) : padX - shift;
            const drawY = Math.round((lh - th) / 2);
            const bright = {r: 1, g: 1, b: 1, a: 0.96 * opacity};
            const dim = {r: 1, g: 1, b: 1, a: 0.44 * opacity};
            drawTextLayout(cr, layout, drawX, drawY, {
                sungColor: bright,
                restColor: wipeX !== null ? dim : null,
                wipeX,
                softEdge,
            });
            cr.restore();

            if (s.style.islandProgress && s.durationUs > 0) {
                const songSec = computeSongSeconds(s.clock, nowUs);
                const frac = Math.max(0, Math.min(1, songSec / (s.durationUs / 1e6)));
                const accent = parseColor(s.style.accentColor, {r: 0.54, g: 0.64, b: 1, a: 1});
                const barH = 1.5 * scale;
                const barY = lh - Math.round(2 * scale);
                cr.setSourceRGBA(1, 1, 1, 0.14 * opacity);
                cr.rectangle(padX, barY, innerW, barH);
                cr.fill();
                cr.setSourceRGBA(accent.r, accent.g, accent.b, 0.92 * opacity);
                cr.rectangle(padX, barY, innerW * frac, barH);
                cr.fill();
            }
        });
    }

    destroy() {
        this._scheduler.stop();
        this._cancelResize();
        if (this._scaleId && this._themeContext) {
            this._themeContext.disconnect(this._scaleId);
            this._scaleId = 0;
        }
        if (this._indicator) {
            this._indicator.destroy();
            this._indicator = null;
            this._canvas = null;
        }
    }
}
