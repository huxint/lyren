import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

import {
    clampFloatingPosition,
    computeLyricSeconds,
    lyricAt,
    parseColor,
    secondaryTracks,
    wordProgress,
} from './lyrics.js';
import {
    LyricScheduler,
    computeWipeX,
    createFittedLayout,
    drawTextLayout,
    getScaleFactor,
    handleVolumeScroll,
    paintArea,
} from './render.js';

const TOOLBAR_H_LOGICAL = 38;

function stateDirPath() {
    return GLib.build_filenamev([GLib.get_user_state_dir(), 'lyren']);
}

function stateFilePath() {
    return GLib.build_filenamev([stateDirPath(), 'gnome-lyrics.json']);
}

function loadSavedLayout() {
    try {
        const [ok, bytes] = GLib.file_get_contents(stateFilePath());
        if (!ok) {
            return {};
        }
        const parsed = JSON.parse(new TextDecoder().decode(bytes));
        return typeof parsed === 'object' && parsed ? parsed : {};
    } catch {
        return {};
    }
}

function saveLayout(data) {
    try {
        GLib.mkdir_with_parents(stateDirPath(), 0o700);
        GLib.file_set_contents(stateFilePath(), JSON.stringify(data));
    } catch {
        // Ignore persistence errors (e.g. read-only state dir).
    }
}

function monitorAtPoint(x, y) {
    const monitors = Main.layoutManager.monitors || [];
    for (const m of monitors) {
        if (x >= m.x && x < m.x + m.width && y >= m.y && y < m.y + m.height) {
            return m;
        }
    }
    return Main.layoutManager.primaryMonitor || {x: 0, y: 0, width: 1920, height: 1080};
}

export class FloatingOverlay {
    constructor(client) {
        this._client = client;
        this._state = client.state;
        this._visible = false;
        this._hovered = false;
        this._dragging = false;
        this._dragMoved = false;
        this._dragStartX = 0;
        this._dragStartY = 0;
        this._dragOriginX = 0;
        this._dragOriginY = 0;
        this._leaveId = 0;
        this._stageCaptureId = 0;
        this._scheduler = new LyricScheduler({
            leadSec: 0,
            onFrame: () => {
                if (this._visible) {
                    this._canvas.queue_repaint();
                }
            },
        });

        const saved = loadSavedLayout();
        this._locked = Boolean(saved.locked);
        this._savedX = typeof saved.x === 'number' ? saved.x : null;
        this._savedY = typeof saved.y === 'number' ? saved.y : null;

        this._root = new St.Widget({
            reactive: false,
            visible: false,
        });

        this._canvas = new St.DrawingArea({
            reactive: !this._locked,
        });
        this._canvas.connect('repaint', area => this._repaint(area));
        this._canvas.connect('enter-event', () => {
            this._onPointerEnter();
            return Clutter.EVENT_PROPAGATE;
        });
        this._canvas.connect('leave-event', () => {
            this._onPointerLeave();
            return Clutter.EVENT_PROPAGATE;
        });
        this._canvas.connect('button-press-event', (_a, event) => this._onButtonPress(event));
        this._canvas.connect('scroll-event', (_a, event) => (this._locked ? Clutter.EVENT_PROPAGATE : handleVolumeScroll(event, this._client)));
        this._root.add_child(this._canvas);

        this._toolbar = this._buildToolbar();
        this._root.add_child(this._toolbar);

        this._unlockBtn = new St.Button({
            style_class: 'lyren-unlock-btn',
            child: new St.Icon({icon_name: 'changes-allow-symbolic', icon_size: 14}),
            opacity: 0,
            reactive: true,
        });
        this._unlockBtn.connect('clicked', () => {
            this._setLocked(false);
        });

        this._unlockZone = new St.Bin({
            reactive: this._locked,
            visible: this._locked,
            child: this._unlockBtn,
            x_align: Clutter.ActorAlign.CENTER,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._unlockZone.connect('enter-event', () => {
            this._unlockBtn.opacity = 255;
            return Clutter.EVENT_PROPAGATE;
        });
        this._unlockZone.connect('leave-event', () => {
            this._unlockBtn.opacity = 0;
            return Clutter.EVENT_PROPAGATE;
        });
        this._root.add_child(this._unlockZone);

        Main.layoutManager.addChrome(this._root, {
            affectsStruts: false,
            trackFullscreen: true,
        });

        this._monitorsId = Main.layoutManager.connect('monitors-changed', () => {
            this._updateGeometry();
        });
        this._themeContext = St.ThemeContext.get_for_stage(global.stage);
        this._scaleId = this._themeContext.connect('notify::scale-factor', () => {
            this._updateGeometry();
            if (this._visible) {
                this._canvas.queue_repaint();
            }
        });

        this._updateGeometry();
    }

    _cancelLeaveTimer() {
        if (this._leaveId) {
            GLib.source_remove(this._leaveId);
            this._leaveId = 0;
        }
    }

    _onPointerEnter() {
        this._cancelLeaveTimer();
        this._hovered = true;
        this._syncToolbarVisibility();
    }

    _onPointerLeave() {
        if (this._dragging) {
            return;
        }
        this._cancelLeaveTimer();
        this._leaveId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 80, () => {
            this._leaveId = 0;
            if (!this._dragging && !this._canvas.hover && !this._toolbar.hover) {
                this._hovered = false;
                this._syncToolbarVisibility();
                if (this._state.style.autoHide) {
                    this.update(this._state);
                }
            }
            return GLib.SOURCE_REMOVE;
        });
    }

    _buildToolbar() {
        const bar = new St.BoxLayout({
            style_class: 'lyren-floating-toolbar',
            reactive: true,
            visible: false,
        });
        bar.connect('enter-event', () => {
            this._onPointerEnter();
            return Clutter.EVENT_PROPAGATE;
        });
        bar.connect('leave-event', () => {
            this._onPointerLeave();
            return Clutter.EVENT_PROPAGATE;
        });

        const makeBtn = (iconName, onClick) => {
            const icon = new St.Icon({icon_name: iconName, icon_size: 14});
            const btn = new St.Button({style_class: 'lyren-floating-btn', child: icon});
            btn.connect('clicked', onClick);
            return {btn, icon};
        };

        this._prevCtrl = makeBtn('media-skip-backward-symbolic', () => this._client.previous());
        this._playCtrl = makeBtn('media-playback-start-symbolic', () => this._client.playPause());
        this._nextCtrl = makeBtn('media-skip-forward-symbolic', () => this._client.next());
        this._auxCtrl = makeBtn('preferences-desktop-locale-symbolic', () => this._client.cycleAux());
        this._panelCtrl = makeBtn('go-top-symbolic', () => this._client.setMode('island'));
        this._lockCtrl = makeBtn('changes-prevent-symbolic', () => this._setLocked(true));
        this._closeCtrl = makeBtn('window-close-symbolic', () => this._client.setEnabled(false));

        bar.add_child(this._prevCtrl.btn);
        bar.add_child(this._playCtrl.btn);
        bar.add_child(this._nextCtrl.btn);
        bar.add_child(new St.Widget({style_class: 'lyren-toolbar-sep'}));
        bar.add_child(this._auxCtrl.btn);
        bar.add_child(this._panelCtrl.btn);
        bar.add_child(this._lockCtrl.btn);
        bar.add_child(this._closeCtrl.btn);
        return bar;
    }

    _setLocked(locked) {
        if (this._locked === locked) {
            return;
        }
        this._locked = locked;
        this._canvas.reactive = !locked;
        this._unlockZone.visible = locked;
        this._unlockZone.reactive = locked;
        if (locked) {
            this._endDrag();
            this._cancelLeaveTimer();
            this._hovered = false;
            this._toolbar.visible = false;
            this._unlockBtn.opacity = 0;
        } else {
            this._hovered = true;
            this._syncToolbarVisibility();
        }
        this._persistLayout();
    }

    _syncToolbarVisibility() {
        const show = this._visible && !this._locked && (this._hovered || this._dragging);
        this._toolbar.visible = show;
        if (show) {
            this._positionToolbar();
        }
    }

    _positionToolbar() {
        const scale = getScaleFactor();
        const [, natW] = this._toolbar.get_preferred_width(-1);
        const w = Math.max(natW, Math.round(200 * scale));
        const margin = Math.round(20 * scale);
        const alignLeft = this._state.style.align === 'left';
        const tx = alignLeft ? margin : Math.round((this._root.width - w) / 2);
        this._toolbar.set_position(Math.max(0, Math.min(this._root.width - w, tx)), 0);
        const unlockSz = Math.round(36 * scale);
        this._unlockZone.set_size(unlockSz, unlockSz);
        const ux = alignLeft ? margin : Math.round((this._root.width - unlockSz) / 2);
        this._unlockZone.set_position(ux, Math.round(scale));
    }

    _onButtonPress(event) {
        if (this._locked || event.get_button() !== Clutter.BUTTON_PRIMARY) {
            return Clutter.EVENT_PROPAGATE;
        }
        const [sx, sy] = event.get_coords();
        this._dragging = true;
        this._dragMoved = false;
        this._dragStartX = sx;
        this._dragStartY = sy;
        this._dragOriginX = this._root.x;
        this._dragOriginY = this._root.y;
        this._stageCaptureId = global.stage.connect('captured-event', (_stage, ev) => this._onStageEvent(ev));
        return Clutter.EVENT_STOP;
    }

    _onStageEvent(event) {
        const type = event.type();
        if (type === Clutter.EventType.MOTION) {
            const [sx, sy] = event.get_coords();
            const rawX = this._dragOriginX + (sx - this._dragStartX);
            const rawY = this._dragOriginY + (sy - this._dragStartY);
            const monitor = monitorAtPoint(sx, sy);
            const pos = clampFloatingPosition(rawX, rawY, this._root.width, this._root.height, monitor, true, getScaleFactor());
            this._root.set_position(pos.x, pos.y);
            this._dragMoved = true;
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.BUTTON_RELEASE && event.get_button() === Clutter.BUTTON_PRIMARY) {
            const moved = this._dragMoved;
            if (moved) {
                this._savedX = this._root.x;
                this._savedY = this._root.y;
            }
            this._endDrag();
            if (moved) {
                this._persistLayout();
            }
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.KEY_PRESS && event.get_key_symbol() === Clutter.KEY_Escape) {
            this._root.set_position(this._dragOriginX, this._dragOriginY);
            this._endDrag();
            return Clutter.EVENT_STOP;
        }
        return Clutter.EVENT_PROPAGATE;
    }

    _endDrag() {
        this._dragging = false;
        this._dragMoved = false;
        if (this._stageCaptureId) {
            global.stage.disconnect(this._stageCaptureId);
            this._stageCaptureId = 0;
        }
    }

    _persistLayout() {
        saveLayout({
            x: this._savedX,
            y: this._savedY,
            locked: this._locked,
        });
    }

    _updateGeometry() {
        const primary = Main.layoutManager.primaryMonitor;
        if (!primary) {
            return;
        }
        const scale = getScaleFactor();
        const anchorX = this._dragging ? this._root.x : this._savedX;
        const anchorY = this._dragging ? this._root.y : this._savedY;
        const monitor = anchorX !== null && anchorY !== null
            ? monitorAtPoint(anchorX + Math.round(32 * scale), anchorY + Math.round(32 * scale))
            : primary;
        const st = this._state.style;
        const size = Math.max(16, Math.min(72, st.fontSize || 30)) * scale;
        const twoLines = st.lines !== 1;
        const romaSz = Math.round(size * 0.5);
        const transSz = Math.round(size * 0.58);
        const wantTrans = (this._state.aux === 'translation' || this._state.aux === 'both') && this._state.hasTranslation;
        const wantRoma = (this._state.aux === 'romanization' || this._state.aux === 'both') && this._state.hasRomanization;
        const rowH = Math.round(size * 1.42) + (wantRoma ? Math.round(romaSz * 1.35) : 0) + (wantTrans ? Math.round(transSz * 1.4) : 0) + Math.round(12 * scale);
        const canvasH = (twoLines ? 2 : 1) * rowH + Math.round(20 * scale);
        const width = Math.min(Math.round(monitor.width * 0.72), Math.max(Math.round(640 * scale), Math.round(size * 28)));
        const [, natToolbarH] = this._toolbar.get_preferred_height(-1);
        const toolbarH = Math.max(Math.round(TOOLBAR_H_LOGICAL * scale), natToolbarH + Math.round(4 * scale));
        const height = toolbarH + canvasH;

        this._root.set_size(width, height);
        this._canvas.set_size(width, canvasH);
        this._canvas.set_position(0, toolbarH);

        const defaultX = monitor.x + Math.round((monitor.width - width) / 2);
        const defaultY = monitor.y + monitor.height - height - Math.round(56 * scale);
        const rawX = anchorX !== null ? anchorX : defaultX;
        const rawY = anchorY !== null ? anchorY : defaultY;
        const pos = clampFloatingPosition(rawX, rawY, width, height, monitor, this._dragging, scale);
        this._root.set_position(pos.x, pos.y);
        this._positionToolbar();
    }

    update(state) {
        this._state = state;
        const playing = state.playbackStatus === 'Playing';
        const hasLyrics = state.lines.length > 0;
        const autoHidden = state.style.autoHide && (!playing || (!hasLyrics && !state.loading)) && !this._hovered && !this._dragging;
        const show = state.connected && state.enabled && state.mode !== 'island' && !autoHidden;

        this._visible = show;
        this._root.visible = show;

        this._playCtrl.icon.icon_name = playing ? 'media-playback-pause-symbolic' : 'media-playback-start-symbolic';
        this._prevCtrl.btn.reactive = state.canPrev;
        this._prevCtrl.btn.opacity = state.canPrev ? 255 : 96;
        this._nextCtrl.btn.reactive = state.canNext;
        this._nextCtrl.btn.opacity = state.canNext ? 255 : 96;
        const hasAux = state.hasTranslation || state.hasRomanization;
        this._auxCtrl.btn.visible = hasAux;
        const auxOn = state.aux !== 'none' && ((state.aux === 'translation' && state.hasTranslation) ||
            (state.aux === 'romanization' && state.hasRomanization) || (state.aux === 'both' && hasAux));
        this._auxCtrl.btn.style_class = auxOn ? 'lyren-floating-btn active' : 'lyren-floating-btn';

        if (!show) {
            this._scheduler.stop();
            this._endDrag();
            return;
        }

        this._updateGeometry();
        this._syncToolbarVisibility();
        this._canvas.queue_repaint();
        this._scheduler.schedule(this._canvas, state, true);
    }

    _repaint(area) {
        paintArea(area, (cr, lw) => {
            const scale = getScaleFactor();
            const st = this._state.style;
            const opacity = Math.max(0.2, Math.min(1.0, st.opacity ?? 1.0));
            const size = Math.max(16, Math.min(72, st.fontSize || 30)) * scale;
            const romaSz = Math.round(size * 0.5);
            const transSz = Math.round(size * 0.58);
            const family = st.fontFamily || '';
            const alignLeft = st.align === 'left';
            const twoLines = st.lines !== 1;
            const padX = Math.round(24 * scale);
            const maxW = Math.max(Math.round(160 * scale), lw - padX * 2);

            const sung = parseColor(st.sungColor, {r: 0.54, g: 0.64, b: 1, a: 1});
            const textCol = parseColor(st.textColor, {r: 1, g: 1, b: 1, a: 1});
            const outline = parseColor(st.outlineColor, {r: 0, g: 0, b: 0, a: 0.63});
            const withAlpha = (c, mult) => ({r: c.r, g: c.g, b: c.b, a: c.a * mult * opacity});

            const lyricSec = computeLyricSeconds(this._state.clock, this._state.offsetMs, GLib.get_monotonic_time());
            const idx = lyricAt(this._state.lines, lyricSec);
            const line0 = idx >= 0 ? this._state.lines[idx] : null;
            const line1 = idx + 1 < this._state.lines.length ? this._state.lines[idx + 1] : null;

            const mainText0 = line0 ? line0.text : (this._state.title || 'Lyren');
            const mainText1 = line1 ? line1.text : (!line0 && this._state.artist ? this._state.artist : '');

            const drawRow = (text, lineObj, topY, active) => {
                if (!text) {
                    return topY;
                }
                const rowPx = active ? size : Math.round(size * 0.76);
                const {layout, width, height, fontPx} = createFittedLayout(cr, text, family, rowPx, maxW, active);
                const x = alignLeft ? padX : Math.round((lw - width) / 2);
                const halo = active ? 1.0 : 0.45;
                const softEdge = fontPx * 0.7;
                const progress = active && lineObj ? wordProgress(lineObj, lyricSec) : null;
                const wipeX = computeWipeX(layout, width, progress, softEdge);
                const leadColor = active ? (lineObj ? withAlpha(sung, 1.0) : withAlpha(textCol, 0.95)) : withAlpha(textCol, 0.58);
                const restColor = withAlpha(textCol, 0.64);
                const outWidth = outline.a > 0.01 ? Math.max(scale, fontPx / 20.0) : 0;

                drawTextLayout(cr, layout, x, topY, {
                    sungColor: leadColor,
                    restColor: wipeX !== null ? restColor : null,
                    outlineColor: withAlpha(outline, halo),
                    outlineWidth: outWidth,
                    wipeX,
                    softEdge,
                });

                let curY = topY + height + Math.round(4 * scale);
                const aux = secondaryTracks(lineObj, this._state.aux);
                if (aux.roma) {
                    const sub = createFittedLayout(cr, aux.roma, family, active ? romaSz : Math.round(romaSz * 0.88), maxW, false);
                    const sx = alignLeft ? padX : Math.round((lw - sub.width) / 2);
                    drawTextLayout(cr, sub.layout, sx, curY, {
                        sungColor: withAlpha(textCol, active ? 0.74 : 0.52),
                        outlineColor: withAlpha(outline, halo * 0.6),
                        outlineWidth: outline.a > 0.01 ? Math.max(0.8 * scale, sub.fontPx / 22.0) : 0,
                    });
                    curY += sub.height + Math.round(3 * scale);
                }
                if (aux.trans) {
                    const sub = createFittedLayout(cr, aux.trans, family, active ? transSz : Math.round(transSz * 0.88), maxW, false);
                    const sx = alignLeft ? padX : Math.round((lw - sub.width) / 2);
                    drawTextLayout(cr, sub.layout, sx, curY, {
                        sungColor: withAlpha(textCol, active ? 0.84 : 0.60),
                        outlineColor: withAlpha(outline, halo * 0.7),
                        outlineWidth: outline.a > 0.01 ? Math.max(0.8 * scale, sub.fontPx / 22.0) : 0,
                    });
                    curY += sub.height + Math.round(3 * scale);
                }
                return curY + Math.round(8 * scale);
            };

            let y = Math.round(8 * scale);
            y = drawRow(mainText0, line0, y, true);
            if (twoLines && mainText1) {
                drawRow(mainText1, line1, y, false);
            }
        });
    }

    destroy() {
        this._scheduler.stop();
        this._cancelLeaveTimer();
        this._endDrag();
        if (this._monitorsId) {
            Main.layoutManager.disconnect(this._monitorsId);
            this._monitorsId = 0;
        }
        if (this._scaleId && this._themeContext) {
            this._themeContext.disconnect(this._scaleId);
            this._scaleId = 0;
        }
        if (this._root) {
            Main.layoutManager.removeChrome(this._root);
            this._root.destroy();
            this._root = null;
        }
    }
}
