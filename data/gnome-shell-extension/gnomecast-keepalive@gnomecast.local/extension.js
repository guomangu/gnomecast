// SPDX-License-Identifier: GPL-3.0-or-later
// Keeps cast windows rendering smoothly across GNOME Wayland workspaces
// by inhibiting Clutter culling and maintaining an invisible 1x1 Clutter.Clone
// in Main.uiGroup while Gnomecast is actively casting a window.

import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';

import { Extension } from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const BUS_NAME = 'org.gnome.NetworkDisplays.KeepAlive';
const OBJECT_PATH = '/org/gnome/NetworkDisplays/KeepAlive';

const DBUS_IFACE = `
<node>
  <interface name="org.gnome.NetworkDisplays.KeepAlive">
    <method name="StartKeepAlive"/>
    <method name="StopKeepAlive"/>
  </interface>
</node>`;

export default class GnomecastKeepAliveExtension extends Extension {
    enable() {
        this._active = false;
        this._tracked = new Map(); // MetaWindowActor -> { clone, destroyId, inhibited }
        this._windowCreatedId = 0;
        this._tickId = 0;
        this._dbus = null;
        this._busOwnerId = 0;

        this._dbus = Gio.DBusExportedObject.wrapJSObject(DBUS_IFACE, this);
        try {
            this._dbus.export(Gio.DBus.session, OBJECT_PATH);
            this._busOwnerId = Gio.bus_own_name(
                Gio.BusType.SESSION,
                BUS_NAME,
                Gio.BusNameOwnerFlags.ALLOW_REPLACEMENT | Gio.BusNameOwnerFlags.REPLACE,
                null,
                null,
                null
            );
        } catch (e) {
            logError(e, 'GnomecastKeepAlive: failed to export D-Bus service');
        }
    }

    disable() {
        this.StopKeepAlive();
        if (this._busOwnerId) {
            Gio.bus_unown_name(this._busOwnerId);
            this._busOwnerId = 0;
        }
        if (this._dbus) {
            try {
                this._dbus.unexport();
            } catch (_e) {
                // ignore
            }
            this._dbus = null;
        }
    }

    StartKeepAlive() {
        if (this._active)
            return;
        this._active = true;

        for (const actor of global.get_window_actors())
            this._trackActor(actor);

        this._windowCreatedId = global.display.connect('window-created', (_display, win) => {
            if (!this._active)
                return;
            GLib.idle_add(GLib.PRIORITY_DEFAULT_IDLE, () => {
                if (!this._active)
                    return GLib.SOURCE_REMOVE;
                const actor = win.get_compositor_private();
                if (actor)
                    this._trackActor(actor);
                return GLib.SOURCE_REMOVE;
            });
        });

        // 30 Hz background redraw pulse ONLY for tracked windows not on the active workspace
        // so Mutter keeps ticking paint passes & wl_surface.frame callbacks smoothly.
        this._tickId = GLib.timeout_add(GLib.PRIORITY_DEFAULT_IDLE, 33, () => {
            if (!this._active)
                return GLib.SOURCE_REMOVE;
            const activeWs = global.workspace_manager.get_active_workspace();
            for (const [actor, entry] of this._tracked.entries()) {
                try {
                    const win = actor.get_meta_window();
                    if (!win || !activeWs || !win.located_on_workspace(activeWs)) {
                        entry.clone.queue_redraw();
                        actor.queue_redraw();
                    }
                } catch (_e) {
                    // Actor may have been destroyed mid-iteration
                }
            }
            return GLib.SOURCE_CONTINUE;
        });
    }

    StopKeepAlive() {
        this._active = false;
        if (this._tickId) {
            GLib.Source.remove(this._tickId);
            this._tickId = 0;
        }
        if (this._windowCreatedId) {
            global.display.disconnect(this._windowCreatedId);
            this._windowCreatedId = 0;
        }
        for (const actor of Array.from(this._tracked.keys()))
            this._untrackActor(actor);
        this._tracked.clear();
    }

    _shouldTrack(actor) {
        if (!actor || this._tracked.has(actor))
            return false;
        const win = actor.get_meta_window();
        if (!win)
            return false;
        if (win.get_window_type() !== Meta.WindowType.NORMAL)
            return false;
        const wmClass = (win.get_wm_class() || '').toLowerCase();
        if (wmClass.includes('gnomecast') || wmClass.includes('network-displays'))
            return false;
        return true;
    }

    _trackActor(actor) {
        if (!this._shouldTrack(actor))
            return;
        try {
            let inhibited = false;
            if (typeof actor.inhibit_culling === 'function') {
                actor.inhibit_culling();
                inhibited = true;
            }
            const clone = new Clutter.Clone({
                source: actor,
                width: 1,
                height: 1,
                x: 0,
                y: 0,
                opacity: 1,
                reactive: false,
            });
            Main.uiGroup.add_child(clone);
            const destroyId = actor.connect('destroy', () => {
                this._untrackActor(actor);
            });
            this._tracked.set(actor, { clone, destroyId, inhibited });
        } catch (e) {
            logError(e, 'GnomecastKeepAlive: failed to track actor');
        }
    }

    _untrackActor(actor) {
        const entry = this._tracked.get(actor);
        if (!entry)
            return;
        this._tracked.delete(actor);
        try {
            if (entry.destroyId)
                actor.disconnect(entry.destroyId);
        } catch (_e) {
            // already destroyed
        }
        try {
            if (entry.inhibited && typeof actor.uninhibit_culling === 'function')
                actor.uninhibit_culling();
        } catch (_e) {
            // already destroyed
        }
        try {
            if (entry.clone) {
                if (entry.clone.get_parent())
                    entry.clone.get_parent().remove_child(entry.clone);
                entry.clone.destroy();
            }
        } catch (_e) {
            // already destroyed
        }
    }
}
