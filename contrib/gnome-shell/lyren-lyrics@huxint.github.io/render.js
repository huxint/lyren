import Cairo from 'gi://cairo';
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Pango from 'gi://Pango';
import PangoCairo from 'gi://PangoCairo';
import St from 'gi://St';

import {
    computeLyricSeconds,
    isLyricMoving,
    lyricAt,
    nextWakeDelayMs,
} from './lyrics.js';

const UTF8 = new TextEncoder();

export function getScaleFactor() {
    return St.ThemeContext.get_for_stage(global.stage)?.scale_factor || 1;
}

export function makeFontDesc(family, px, semibold = false) {
    const desc = new Pango.FontDescription();
    if (family) {
        desc.set_family(family);
    }
    desc.set_weight(semibold ? Pango.Weight.SEMIBOLD : Pango.Weight.NORMAL);
    desc.set_absolute_size(Math.round(Math.max(8, px) * Pango.SCALE));
    return desc;
}

export function createFittedLayout(cr, text, family, basePx, maxWidth, semibold = false, minScale = 0.7) {
    const layout = PangoCairo.create_layout(cr);
    layout.set_text(text, -1);
    layout.set_single_paragraph_mode(true);
    layout.set_font_description(makeFontDesc(family, basePx, semibold));

    let [pw, ph] = layout.get_pixel_size();
    let px = basePx;
    if (maxWidth > 0 && pw > maxWidth) {
        const shrunk = Math.max(basePx * minScale, basePx * (maxWidth / Math.max(pw, 1)));
        if (shrunk < basePx - 0.2) {
            px = shrunk;
            layout.set_font_description(makeFontDesc(family, px, semibold));
            [pw, ph] = layout.get_pixel_size();
        }
        if (pw > maxWidth) {
            layout.set_width(Math.round(maxWidth * Pango.SCALE));
            layout.set_ellipsize(Pango.EllipsizeMode.END);
            [pw, ph] = layout.get_pixel_size();
        }
    }
    return {layout, width: pw, height: ph, fontPx: px};
}

export function computeWipeX(layout, layoutWidth, progress, softEdge = 16) {
    if (!progress || !progress.hasWords) {
        return null;
    }
    if (progress.before) {
        return -softEdge;
    }
    if (progress.done) {
        return layoutWidth + softEdge;
    }
    const text = layout.get_text();
    const textBytes = text.length > 0 ? UTF8.encode(text).length : 0;
    const edgeX = bytePos => {
        if (bytePos <= 0) {
            return -softEdge;
        }
        if (textBytes > 0 && bytePos >= textBytes) {
            return layoutWidth + softEdge;
        }
        return layout.index_to_pos(bytePos).x / Pango.SCALE;
    };
    const startX = edgeX(progress.fromByte);
    let endX = progress.toByte > progress.fromByte
        ? edgeX(progress.toByte)
        : (layout.index_to_pos(progress.fromByte).x + layout.index_to_pos(progress.fromByte).width) / Pango.SCALE;
    endX = Math.max(startX, endX);
    return startX + (endX - startX) * progress.fraction;
}

export function drawTextLayout(cr, layout, x, y, {sungColor, restColor, outlineColor, outlineWidth = 0, wipeX = null, softEdge = 16}) {
    if (outlineWidth > 0 && outlineColor && outlineColor.a > 0.01) {
        cr.save();
        cr.moveTo(x, y);
        PangoCairo.layout_path(cr, layout);
        cr.setSourceRGBA(outlineColor.r, outlineColor.g, outlineColor.b, outlineColor.a);
        cr.setLineWidth(outlineWidth * 2);
        cr.setLineJoin(Cairo.LineJoin.ROUND);
        cr.stroke();
        cr.restore();
    }

    cr.save();
    cr.moveTo(x, y);
    if (wipeX !== null && restColor) {
        const half = Math.max(2, softEdge * 0.5);
        const grad = new Cairo.LinearGradient(x + wipeX - half, 0, x + wipeX + half, 0);
        grad.addColorStopRGBA(0, sungColor.r, sungColor.g, sungColor.b, sungColor.a);
        grad.addColorStopRGBA(1, restColor.r, restColor.g, restColor.b, restColor.a);
        cr.setSource(grad);
    } else {
        cr.setSourceRGBA(sungColor.r, sungColor.g, sungColor.b, sungColor.a);
    }
    PangoCairo.show_layout(cr, layout);
    cr.restore();
}

export function paintArea(area, draw) {
    const cr = area.get_context();
    if (!cr) {
        return;
    }
    try {
        const [sw, sh] = area.get_surface_size();
        const lw = area.width;
        const lh = area.height;
        if (lw <= 0 || lh <= 0) {
            return;
        }
        cr.save();
        cr.scale(sw / lw, sh / lh);
        draw(cr, lw, lh);
        cr.restore();
    } finally {
        cr.$dispose();
    }
}

export function handleVolumeScroll(event, client) {
    const dir = event.get_scroll_direction();
    if (dir === Clutter.ScrollDirection.UP) {
        client.adjustVolume(0.05);
        return Clutter.EVENT_STOP;
    }
    if (dir === Clutter.ScrollDirection.DOWN) {
        client.adjustVolume(-0.05);
        return Clutter.EVENT_STOP;
    }
    if (dir === Clutter.ScrollDirection.SMOOTH) {
        const [, dy] = event.get_scroll_delta();
        if (Math.abs(dy) > 0.01) {
            client.adjustVolume(-dy * 0.04);
            return Clutter.EVENT_STOP;
        }
    }
    return Clutter.EVENT_PROPAGATE;
}

// Drives 60fps tick callbacks during active word-timed lyrics and sleeps via GLib timeout between lines.
export class LyricScheduler {
    constructor({leadSec = 0, onFrame}) {
        this._leadSec = leadSec;
        this._onFrame = onFrame;
        this._actor = null;
        this._tickId = 0;
        this._wakeId = 0;
        this._lastIdx = -2;
    }

    stop() {
        if (this._tickId && this._actor) {
            this._actor.remove_tick_callback(this._tickId);
        }
        this._tickId = 0;
        if (this._wakeId) {
            GLib.source_remove(this._wakeId);
            this._wakeId = 0;
        }
        this._lastIdx = -2;
    }

    schedule(actor, state, visible, maxIdleMs = null) {
        this.stop();
        this._actor = actor;
        if (!visible || !actor || !state.clock.advancing) {
            return;
        }
        const lyricSec = computeLyricSeconds(state.clock, state.offsetMs, GLib.get_monotonic_time()) + this._leadSec;
        const idx = lyricAt(state.lines, lyricSec);
        this._lastIdx = idx;
        const cur = idx >= 0 ? state.lines[idx] : null;
        if (cur && isLyricMoving(cur, lyricSec)) {
            this._tickId = actor.add_tick_callback(() => {
                if (!this._tickId) {
                    return GLib.SOURCE_REMOVE;
                }
                const tSec = computeLyricSeconds(state.clock, state.offsetMs, GLib.get_monotonic_time()) + this._leadSec;
                const i = lyricAt(state.lines, tSec);
                const lineChanged = i !== this._lastIdx;
                this._lastIdx = i;
                this._onFrame(lineChanged);
                const line = i >= 0 ? state.lines[i] : null;
                if (!line || !isLyricMoving(line, tSec)) {
                    this._tickId = 0;
                    this.schedule(actor, state, visible, maxIdleMs);
                    return GLib.SOURCE_REMOVE;
                }
                return GLib.SOURCE_CONTINUE;
            });
            return;
        }
        let delayMs = nextWakeDelayMs(state.lines, idx, lyricSec, state.clock.rate);
        if (maxIdleMs !== null) {
            delayMs = delayMs === null ? maxIdleMs : Math.min(delayMs, maxIdleMs);
        }
        if (delayMs !== null) {
            this._wakeId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, delayMs, () => {
                this._wakeId = 0;
                const tSec = computeLyricSeconds(state.clock, state.offsetMs, GLib.get_monotonic_time()) + this._leadSec;
                const i = lyricAt(state.lines, tSec);
                const lineChanged = i !== this._lastIdx;
                this._lastIdx = i;
                this._onFrame(lineChanged);
                this.schedule(actor, state, visible, maxIdleMs);
                return GLib.SOURCE_REMOVE;
            });
        }
    }
}
