import GObject from 'gi://GObject';
import Gio from 'gi://Gio';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as QuickSettings from 'resource:///org/gnome/shell/ui/quickSettings.js';

const AutoRotateToggle = GObject.registerClass(
class AutoRotateToggle extends QuickSettings.QuickToggle {
    _init() {
        super._init({
            title: '自动旋转',
            iconName: 'rotation-allowed-symbolic',
            toggleMode: true,
        });

        this._settings = new Gio.Settings({
            schema_id: 'org.gnome.settings-daemon.peripherals.touchscreen',
        });

        this._sync = () => {
            const locked = this._settings.get_boolean('orientation-lock');
            this.checked = !locked;
            this.iconName = locked ? 'rotation-locked-symbolic' : 'rotation-allowed-symbolic';
        };

        this._changedId = this._settings.connect('changed::orientation-lock', this._sync);
        this.connect('clicked', () => {
            const locked = this._settings.get_boolean('orientation-lock');
            this._settings.set_boolean('orientation-lock', !locked);
        });
        this._sync();
    }

    destroy() {
        if (this._changedId) {
            this._settings.disconnect(this._changedId);
            this._changedId = 0;
        }
        super.destroy();
    }
});

const AutoRotateIndicator = GObject.registerClass(
class AutoRotateIndicator extends QuickSettings.SystemIndicator {
    _init() {
        super._init();
        this._toggle = new AutoRotateToggle();
        this.quickSettingsItems.push(this._toggle);
    }

    destroy() {
        this.quickSettingsItems.forEach(item => item.destroy());
        super.destroy();
    }
});

export default class J716FAutoRotateQSExtension extends Extension {
    enable() {
        this._indicator = new AutoRotateIndicator();
        Main.panel.statusArea.quickSettings.addExternalIndicator(this._indicator);
    }

    disable() {
        if (this._indicator) {
            this._indicator.destroy();
            this._indicator = null;
        }
    }
}
