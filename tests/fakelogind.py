#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The one thing the daemon wants from logind: a moment before going to sleep.

Reads "sleep" and "wake" and says when the delay is asked for and given back.
"""

import os
import sys
import threading

try:
    from gi.repository import Gio, GLib
except ImportError:
    sys.exit("needs PyGObject")

PATH = "/org/freedesktop/login1"
MANAGER = "org.freedesktop.login1.Manager"
INTERFACE = f"""<node><interface name="{MANAGER}">
  <method name="Inhibit">
    <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/>
    <arg type="s" direction="in"/><arg type="h" direction="out"/>
  </method>
  <signal name="PrepareForSleep"><arg type="b"/></signal>
</interface></node>"""


def say(text):
    print(text, flush=True)


def inhibit(_bus, _sender, _path, _interface, _method, _arguments, invocation):
    ours, theirs = os.pipe()
    handles = Gio.UnixFDList.new()
    handles.append(theirs)
    os.close(theirs)
    invocation.return_value_with_unix_fd_list(GLib.Variant("(h)", (0,)), handles)

    def wait():
        os.read(ours, 1)  # ends when the last copy of the other end is closed
        os.close(ours)
        say("released")
    say("delayed")
    threading.Thread(target=wait, daemon=True).start()


bus = Gio.bus_get_sync(Gio.BusType.SYSTEM)
bus.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(INTERFACE).interfaces[0], inhibit)
Gio.bus_own_name_on_connection(bus, "org.freedesktop.login1", Gio.BusNameOwnerFlags.NONE,
                               lambda *_: say("ready"), None)


def commands():
    for line in sys.stdin:
        bus.emit_signal(None, PATH, MANAGER, "PrepareForSleep", GLib.Variant("(b)", (line.strip() == "sleep",)))


threading.Thread(target=commands, daemon=True).start()
GLib.MainLoop().run()
