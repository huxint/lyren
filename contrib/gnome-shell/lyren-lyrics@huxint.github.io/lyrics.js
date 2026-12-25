// Pure lyrics timeline, color, and geometry helpers (no GNOME Shell imports; unit-testable in standalone GJS).

export const LYRIC_LEAD_SEC = 0.04;

export function parseColor(hex, fallback = {r: 1, g: 1, b: 1, a: 1}) {
    if (typeof hex !== 'string' || !hex.startsWith('#')) {
        return fallback;
    }
    const raw = hex.slice(1);
    if (raw.length === 3 || raw.length === 4) {
        const r = parseInt(raw[0] + raw[0], 16);
        const g = parseInt(raw[1] + raw[1], 16);
        const b = parseInt(raw[2] + raw[2], 16);
        const a = raw.length === 4 ? parseInt(raw[3] + raw[3], 16) : 255;
        if ([r, g, b, a].some(Number.isNaN)) {
            return fallback;
        }
        return {r: r / 255, g: g / 255, b: b / 255, a: a / 255};
    }
    if (raw.length === 6 || raw.length === 8) {
        const r = parseInt(raw.slice(0, 2), 16);
        const g = parseInt(raw.slice(2, 4), 16);
        const b = parseInt(raw.slice(4, 6), 16);
        const a = raw.length === 8 ? parseInt(raw.slice(6, 8), 16) : 255;
        if ([r, g, b, a].some(Number.isNaN)) {
            return fallback;
        }
        return {r: r / 255, g: g / 255, b: b / 255, a: a / 255};
    }
    return fallback;
}

export function computeSongSeconds(clock, nowMonotonicUs) {
    if (!clock) {
        return 0;
    }
    const baseUs = clock.positionUs ?? 0;
    if (!clock.advancing) {
        return Math.max(0, baseUs / 1e6);
    }
    const dtUs = Math.max(0, nowMonotonicUs - (clock.monotonicUs ?? nowMonotonicUs));
    const rate = clock.rate > 0 ? clock.rate : 1.0;
    return Math.max(0, (baseUs + dtUs * rate) / 1e6);
}

export function computeLyricSeconds(clock, offsetMs, nowMonotonicUs) {
    return computeSongSeconds(clock, nowMonotonicUs) + (offsetMs ?? 0) / 1000.0;
}

// Index of the last line whose time <= lyricSec, or -1 before the first line.
export function lyricAt(lines, lyricSec) {
    if (!lines || lines.length === 0) {
        return -1;
    }
    let lo = 0;
    let hi = lines.length - 1;
    let best = -1;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (lines[mid].time <= lyricSec) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

// Evaluates word-level karaoke progress for a line at lyricSec.
// Returns {hasWords, done, before, fromByte, toByte, fraction} where byte offsets are UTF-8 boundaries.
export function wordProgress(line, lyricSec) {
    if (!line || !line.words || line.words.length === 0) {
        return {hasWords: false, done: false, before: false, fromByte: 0, toByte: 0, fraction: 0};
    }
    const words = line.words;
    const tMs = lyricSec * 1000.0;
    if (tMs < words[0].startMs) {
        return {hasWords: true, done: false, before: true, fromByte: 0, toByte: 0, fraction: 0};
    }
    let idx = 0;
    for (let i = 0; i < words.length; i++) {
        if (words[i].startMs <= tMs) {
            idx = i;
        } else {
            break;
        }
    }
    const w = words[idx];
    const endMs = w.startMs + w.durationMs;
    if (idx === words.length - 1 && tMs >= endMs) {
        return {hasWords: true, done: true, before: false, fromByte: w.to, toByte: w.to, fraction: 1};
    }
    const frac = w.durationMs > 0 ? Math.max(0, Math.min(1, (tMs - w.startMs) / w.durationMs)) : 1;
    return {
        hasWords: true,
        done: false,
        before: false,
        fromByte: w.from,
        toByte: w.to,
        fraction: frac,
    };
}

export function isLyricMoving(line, lyricSec) {
    if (!line || !line.words || line.words.length === 0) {
        return false;
    }
    const first = line.words[0];
    const last = line.words[line.words.length - 1];
    const tMs = lyricSec * 1000.0;
    return tMs >= first.startMs - 50 && tMs <= last.startMs + last.durationMs + 120;
}

export function nextWakeDelayMs(lines, currentIndex, lyricSec, rate = 1.0) {
    if (!lines || lines.length === 0) {
        return null;
    }
    let targetSec = null;
    const cur = currentIndex >= 0 && currentIndex < lines.length ? lines[currentIndex] : null;
    if (cur && cur.words && cur.words.length > 0) {
        const wordLeadSec = (cur.words[0].startMs - 50) / 1000.0;
        if (wordLeadSec > lyricSec) {
            targetSec = wordLeadSec;
        }
    }
    if (currentIndex + 1 < lines.length) {
        const nextTime = lines[currentIndex + 1].time;
        targetSec = targetSec === null ? nextTime : Math.min(targetSec, nextTime);
    }
    if (targetSec === null) {
        return null;
    }
    const mediaSec = targetSec - lyricSec;
    if (mediaSec <= 0) {
        return 16;
    }
    const speed = rate > 0 ? rate : 1.0;
    return Math.max(16, Math.min(60000, Math.ceil((mediaSec / speed) * 1000)));
}

export function secondaryTracks(line, aux) {
    if (!line) {
        return {roma: '', trans: ''};
    }
    const wantTrans = aux === 'translation' || aux === 'both';
    const wantRoma = aux === 'romanization' || aux === 'both';
    return {
        roma: wantRoma ? (line.romanization || '') : '',
        trans: wantTrans ? (line.translation || '') : '',
    };
}

export function clampFloatingPosition(x, y, width, height, monitor, snapCenter = false, scale = 1) {
    const edge = Math.round(8 * scale);
    const minX = monitor.x + edge;
    const maxX = Math.max(minX, monitor.x + monitor.width - width - edge);
    const minY = monitor.y + edge;
    const maxY = Math.max(minY, monitor.y + monitor.height - height - edge);
    let nx = Math.max(minX, Math.min(maxX, x));
    const ny = Math.max(minY, Math.min(maxY, y));
    if (snapCenter) {
        const centerX = monitor.x + (monitor.width - width) / 2;
        if (Math.abs(nx - centerX) <= Math.round(18 * scale)) {
            nx = Math.round(centerX);
        }
    }
    return {x: Math.round(nx), y: Math.round(ny)};
}

export function formatOffset(offsetMs) {
    if (!offsetMs) {
        return '0.0s';
    }
    const sec = offsetMs / 1000.0;
    return `${sec > 0 ? '+' : ''}${sec.toFixed(1)}s`;
}
