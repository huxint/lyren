import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

import {LyricsClient} from './dbus.js';
import {FloatingOverlay} from './floating.js';
import {PanelLyrics} from './panel.js';

export default class LyrenLyricsExtension extends Extension {
    enable() {
        this._client = new LyricsClient(state => {
            this._floating?.update(state);
            this._panel?.update(state);
        });
        this._floating = new FloatingOverlay(this._client);
        this._panel = new PanelLyrics(this._client);
    }

    disable() {
        this._floating?.destroy();
        this._floating = null;
        this._panel?.destroy();
        this._panel = null;
        this._client?.destroy();
        this._client = null;
    }
}
