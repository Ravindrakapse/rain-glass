// Rain Glass for GNOME Shell: press Ctrl+Alt+R and the whole desktop is seen through a rainy window.

import GObject from 'gi://GObject';
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';
import St from 'gi://St';
import Shell from 'gi://Shell';
import Meta from 'gi://Meta';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

import {RainEffect} from './rainEffect.js';
import {RainSimulation, preset} from './simulation.js';
import {RainSound} from './sound.js';

const FOG = [{blurPx: 0, fog: 0.06}, {blurPx: 6, fog: 0.18}, {blurPx: 12, fog: 0.26}, {blurPx: 18, fog: 0.38}];

function lookFor(fogLevel) {
    return {
        threshold: 0.2399, fieldK: 1.4, slope: 1.0, refrBase: 1.0, refrK: 1.8,
        bodyGain: 0.55, rimWidth: 0.28, spec: 1.0, specPow: 140, glow: 1.1, glowWhite: 0.7,
        contactDark: 0.5, trailLo: 0.30, trailHi: 0.50, trailDark: 0.08, trailEdge: 0.75,
        mistDensity: 0.35, mistMaxR: 1.2, mistLife: 70,
        ...FOG[Math.max(0, Math.min(3, fogLevel))],
    };
}

// Optional overrides from ~/.config/rain-glass/tuning.json ({"maxR": 14, "fog": 0.3, ...})
function loadTuning() {
    try {
        const path = GLib.build_filenamev([GLib.get_user_config_dir(), 'rain-glass', 'tuning.json']);
        const [ok, bytes] = GLib.file_get_contents(path);
        return ok ? JSON.parse(new TextDecoder().decode(bytes)) : {};
    } catch {
        return {};
    }
}

const Indicator = GObject.registerClass(
class RainGlassIndicator extends PanelMenu.Button {
    _init(ext) {
        super._init(0.0, 'Rain Glass');
        this._ext = ext;
        this._icon = new St.Icon({icon_name: 'weather-showers-symbolic', style_class: 'system-status-icon'});
        this.add_child(this._icon);

        this._switch = new PopupMenu.PopupSwitchMenuItem('Rain on the glass', false);
        this._switch.connect('toggled', (_item, on) => (on ? ext.start() : ext.stop()));
        this.menu.addMenuItem(this._switch);
        const hint = new PopupMenu.PopupMenuItem('Shortcut: Ctrl+Alt+R', {reactive: false});
        this.menu.addMenuItem(hint);
        this.menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());

        this._choices = [];
        this._choice('Rain', 'intensity', ['Drizzle', 'Rain', 'Downpour']);
        this._choice('Glass Fog', 'fog', ['Clear', 'Light', 'Medium', 'Heavy']);
        this._choice('Performance', 'smooth', ['Cool — 30 fps (less heat)', 'Smooth — 60 fps'], true);
        this._sound = new PopupMenu.PopupSwitchMenuItem('Rain Sound', ext.settings.get_boolean('sound'));
        this._sound.connect('toggled', (_item, on) => ext.settings.set_boolean('sound', on));
        this.menu.addMenuItem(this._sound);
        this.sync();
    }

    _choice(title, key, names, isBool = false) {
        const sub = new PopupMenu.PopupSubMenuMenuItem(title);
        const items = names.map((name, i) => {
            const item = new PopupMenu.PopupMenuItem(name);
            item.connect('activate', () => (isBool ? this._ext.settings.set_boolean(key, i === 1) : this._ext.settings.set_int(key, i)));
            sub.menu.addMenuItem(item);
            return item;
        });
        this._choices.push({key, items, isBool});
        this.menu.addMenuItem(sub);
    }

    sync() {
        const s = this._ext.settings;
        const check = PopupMenu.Ornament.CHECK ?? PopupMenu.Ornament.DOT;
        for (const {key, items, isBool} of this._choices) {
            const value = isBool ? (s.get_boolean(key) ? 1 : 0) : s.get_int(key);
            items.forEach((item, i) => item.setOrnament(i === value ? check : PopupMenu.Ornament.NONE));
        }
        this._switch.setToggleState(this._ext.active);
        this._sound.setToggleState(s.get_boolean('sound'));
        this._icon.opacity = this._ext.active ? 255 : 170;
    }
});

export default class RainGlassExtension extends Extension {
    enable() {
        this.settings = this.getSettings();
        this.active = false;
        this._fade = 0;
        this._sound = new RainSound(this.path);
        this._indicator = new Indicator(this);
        Main.panel.addToStatusArea(this.uuid, this._indicator);
        Main.wm.addKeybinding('toggle-rain', this.settings, Meta.KeyBindingFlags.NONE, Shell.ActionMode.ALL, () => this.toggle());
        this._settingsId = this.settings.connect('changed', () => this._applySettings());

        const selftest = GLib.getenv('RAINGLASS_SELFTEST');
        if (selftest)
            this._selftest(selftest);
    }

    disable() {
        Main.wm.removeKeybinding('toggle-rain');
        this.settings.disconnect(this._settingsId);
        this._stopTimer();
        if (this._effect) {
            Main.uiGroup.remove_effect(this._effect);
            this._effect = null;
        }
        this._sound.destroy();
        this._indicator.destroy();
        this._indicator = null;
        this._sim = null;
        this.settings = null;
        this.active = false;
    }

    toggle() {
        if (this.active)
            this.stop();
        else
            this.start();
    }

    start() {
        if (this.active)
            return;
        this.active = true;
        const [w, h] = this._size();
        if (!this._effect) {
            this._effect = new RainEffect();
            Main.uiGroup.add_effect_with_name('rain-glass', this._effect);
            this._sim = new RainSimulation(w, h, preset(this.settings.get_int('intensity')));
            this._sim.reset(true);
            this._fade = 0;
        }
        this._applySettings();
        this._indicator?.sync();
    }

    stop() {
        if (!this.active)
            return;
        this.active = false;
        this._sound.stop();
        this._indicator?.sync();
    }

    _size() {
        return [Math.max(Main.uiGroup.width, global.stage.width, 1), Math.max(Main.uiGroup.height, global.stage.height, 1)];
    }

    _applySettings() {
        const s = this.settings;
        const tuning = loadTuning();
        this._look = {...lookFor(s.get_int('fog')), ...tuning};
        if (this._sim)
            this._sim.params = {...preset(s.get_int('intensity')), ...tuning};
        this._fps = tuning.fps ?? (s.get_boolean('smooth') ? 60 : 30);
        if (this.active && s.get_boolean('sound'))
            this._sound.start(s.get_double('volume'));
        else
            this._sound.stop();
        if (this._effect) {
            this._stopTimer();
            this._startTimer();
        }
        this._indicator?.sync();
    }

    _startTimer() {
        this._last = GLib.get_monotonic_time();
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, Math.round(1000 / this._fps), () => this._tick());
    }

    _stopTimer() {
        if (this._timer)
            GLib.source_remove(this._timer);
        this._timer = 0;
    }

    _tick() {
        const now = GLib.get_monotonic_time();
        const dt = Math.min((now - this._last) / 1e6, 0.05);
        this._last = now;
        this._fade = this.active ? Math.min(1, this._fade + dt / 0.9) : Math.max(0, this._fade - dt / 0.45);
        if (!this.active && this._fade <= 0) {  // faded out: take the effect off the desktop entirely
            Main.uiGroup.remove_effect(this._effect);
            this._effect = null;
            this._sim = null;
            this._timer = 0;
            return GLib.SOURCE_REMOVE;
        }
        const [w, h] = this._size();
        this._sim.resize(w, h);
        this._sim.step(dt * 60);
        const f = this._fade * this._fade * (3 - 2 * this._fade);
        this._effect.update(this._sim, this._look, f);
        this._effect.queue_repaint();
        return GLib.SOURCE_CONTINUE;
    }

    // CI self-test: cover the desktop with a test image, start the rain, screenshot it.
    _selftest(path) {
        const run = () => {
            Main.overview.hide();
            const img = GLib.build_filenamev([this.path, 'selftest-desktop.png']);
            if (GLib.file_test(img, GLib.FileTest.EXISTS)) {
                const bg = new St.Widget({
                    style: `background-image: url("file://${img}"); background-size: cover;`,
                    x: 0, y: 0, width: global.stage.width, height: global.stage.height,
                });
                Main.uiGroup.add_child(bg);
            }
            this.start();
            GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 12, () => {
                const shot = new Shell.Screenshot();
                const stream = Gio.File.new_for_path(path).replace(null, false, Gio.FileCreateFlags.NONE, null);
                const stats = `drops=${this._sim?.drops.length} streaks=${this._sim?.streaks.length}`;
                shot.screenshot(false, stream, (s, res) => {
                    let result;
                    try {
                        s.screenshot_finish(res);
                        stream.close(null);
                        result = `RAINGLASS SELFTEST OK ${stats}`;
                    } catch (e) {
                        result = `RAINGLASS SELFTEST FAILED ${e}`;
                    }
                    // the marker is written only after the PNG is complete
                    GLib.file_set_contents(`${path}.done`, result);
                    print(result);
                    this.stop();
                });
                return GLib.SOURCE_REMOVE;
            });
        };
        if (Main.layoutManager._startingUp)
            Main.layoutManager.connect('startup-complete', run);
        else
            run();
    }
}
