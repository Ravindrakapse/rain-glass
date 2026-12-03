// Looping rain + distant thunder ambience (sounds/rain.ogg, rendered from the same synth as the
// macOS/Windows apps). GStreamer is loaded lazily so a system without it just stays silent.

import GLib from 'gi://GLib';

export class RainSound {
    constructor(dir) {
        this._uri = GLib.filename_to_uri(GLib.build_filenamev([dir, 'sounds', 'rain.ogg']), null);
        this._play = null;
        this._busId = 0;
    }

    async start(volume) {
        try {
            const {default: Gst} = await import('gi://Gst');
            if (!Gst.is_initialized())
                Gst.init(null);
            if (!this._play) {
                this._play = Gst.ElementFactory.make('playbin', 'rain-glass');
                if (!this._play)
                    return;
                this._play.set_property('uri', this._uri);
                const bus = this._play.get_bus();
                bus.add_signal_watch();
                this._bus = bus;
                this._busId = bus.connect('message::eos', () => this._play.seek_simple(Gst.Format.TIME, Gst.SeekFlags.FLUSH, 0));
                this._Gst = Gst;
            }
            this._play.set_property('volume', volume);
            this._play.set_state(Gst.State.PLAYING);
        } catch (e) {
            console.warn(`Rain Glass: no sound (${e})`);
        }
    }

    stop() {
        if (this._play)
            this._play.set_state(this._Gst.State.PAUSED);
    }

    destroy() {
        if (this._play) {
            this._play.set_state(this._Gst.State.NULL);
            if (this._busId)
                this._bus.disconnect(this._busId);
            this._bus.remove_signal_watch();
        }
        this._play = null;
    }
}
