#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"

tmp=$(mktemp -d)
dbus_pid=
portal_pid=
cleanup() {
    [ -n "$portal_pid" ] && kill "$portal_pid" 2>/dev/null || true
    [ -n "$dbus_pid" ] && kill "$dbus_pid" 2>/dev/null || true
    rm -rf "$tmp"
}
trap cleanup EXIT

dir=$tmp/steamrtarm64
mkdir "$dir"
cc=(${CC:-cc} -O2 -Wall -Wextra -Werror -fno-builtin-strstr)

# Build mock vgui2_s.so with full RELRO so vtable pages are r--p like Valve's.
"${cc[@]}" -DVGUI2_MOCK -fPIC -shared -Wl,-z,relro,-z,now file-dialog.c -o "$dir/vgui2_s.so"
"${cc[@]}" file-dialog.c -ldl -o "$dir/steam"
ln "$dir/steam" "$dir/fossilize_replay"

shim=$PWD/../file-dialog/steam-file-dialog.so
shader_shim=$PWD/../shader-cache/steam-shader-cache.so

# Start a private session D-Bus daemon.
dbus_addr=$(dbus-daemon --session --fork --print-address=1 --print-pid=3 3>"$tmp/dbus.pid")
dbus_pid=$(cat "$tmp/dbus.pid")
export DBUS_SESSION_BUS_ADDRESS="$dbus_addr"

# Start a mock org.freedesktop.portal.FileChooser service on the private bus.
log=$tmp/portal-calls.jsonl
ready=$tmp/portal.ready
python3 - "$log" "$ready" <<'PY' &
import json
import sys
from gi.repository import Gio, GLib

log_path, ready_path = sys.argv[1], sys.argv[2]

INTROSPECTION_XML = """
<node>
  <interface name="org.freedesktop.portal.FileChooser">
    <method name="OpenFile">
      <arg type="s" name="parent_window" direction="in"/>
      <arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="o" name="handle" direction="out"/>
    </method>
    <method name="SaveFile">
      <arg type="s" name="parent_window" direction="in"/>
      <arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="o" name="handle" direction="out"/>
    </method>
  </interface>
</node>
"""

RESPONSES = {
    "Add Non-Steam Game": (0, ["file:///opt/games/my-game.desktop"]),
    "Select Steam Library Folder": (0, ["file:///mnt/nvme/SteamLibrary"]),
    "Export Clip": (0, ["file:///home/user/Videos/clip.mp4"]),
    "Cancel Me": (1, []),
    "Unicode Path": (0, ["file:///home/user/My%20Games/%E6%97%A5%E6%9C%AC%E8%AA%9E/game%201.exe"]),
    "Non File URI": (0, ["https://example.com/file.bin"]),
    "Too Long Path": (0, ["file:///this/path/is/longer/than/small/buffer"]),
    "Custom Path": (0, ["file:///tmp/from-custom-handle"]),
}

def unpack_options(opts_variant):
    out = {}
    for i in range(opts_variant.n_children()):
        entry = opts_variant.get_child_value(i)
        key = entry.get_child_value(0).get_string()
        val = entry.get_child_value(1).get_variant()
        if key == "current_folder":
            raw = val.get_data_as_bytes().get_data()
            out[key] = {
                "nul_terminated": raw.endswith(b"\x00"),
                "value": raw.rstrip(b"\x00").decode("utf-8", errors="replace"),
            }
        else:
            out[key] = val.unpack()
    return out

def on_method_call(conn, sender, obj_path, iface_name, method_name, params, invocation):
    parent_window = params.get_child_value(0).get_string()
    title = params.get_child_value(1).get_string()
    opts_variant = params.get_child_value(2)
    opts = unpack_options(opts_variant)

    sender_clean = sender.lstrip(":").replace(".", "_")
    token = opts.get("handle_token", "default")
    if title == "Custom Path":
        req_path = "/org/freedesktop/portal/desktop/request/custom/handle1"
    else:
        req_path = f"/org/freedesktop/portal/desktop/request/{sender_clean}/{token}"

    with open(log_path, "a", encoding="utf-8") as f:
        f.write(json.dumps({
            "method": method_name,
            "parent_window": parent_window,
            "title": title,
            "options": opts,
            "request_path": req_path,
        }) + "\n")

    invocation.return_value(GLib.Variant("(o)", (req_path,)))

    code, uris = RESPONSES.get(title, (2, []))
    delay_ms = 25 if title == "Custom Path" else 5

    def emit_response():
        results = {}
        if uris:
            results["uris"] = GLib.Variant("as", uris)
        conn.emit_signal(
            sender,
            req_path,
            "org.freedesktop.portal.Request",
            "Response",
            GLib.Variant("(ua{sv})", (code, results)),
        )
        return False

    GLib.timeout_add(delay_ms, emit_response)

loop = GLib.MainLoop()
node_info = Gio.DBusNodeInfo.new_for_xml(INTROSPECTION_XML)

def on_bus_acquired(conn, _name):
    conn.register_object(
        "/org/freedesktop/portal/desktop",
        node_info.interfaces[0],
        on_method_call,
        None,
        None,
    )

def on_name_acquired(_conn, _name):
    with open(ready_path, "w", encoding="utf-8") as f:
        f.write("ready\n")

Gio.bus_own_name(
    Gio.BusType.SESSION,
    "org.freedesktop.portal.Desktop",
    Gio.BusNameOwnerFlags.NONE,
    on_bus_acquired,
    on_name_acquired,
    None,
)
loop.run()
PY
portal_pid=$!

for _ in $(seq 1 100); do
    [ -f "$ready" ] && break
    sleep 0.05
done
[ -f "$ready" ]

# 1-6 + VGUI_Surface041 auto-disable checks via portal.
unset LD_PRELOAD EXPECTED_PRELOAD MOCK_VGUI_REAL
LD_PRELOAD="$shim" "$dir/steam" portal "$dir/vgui2_s.so"

# Verify exact portal calls recorded (8 calls; VGUI_Surface041 must NOT trigger a 9th).
python3 - "$log" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as f:
    calls = [json.loads(line) for line in f if line.strip()]

assert len(calls) == 8, f"expected 8 portal calls, got {len(calls)}: {calls}"

# Call 0: OpenFile with filters (Add Non-Steam Game)
c0 = calls[0]
assert c0["method"] == "OpenFile", c0
assert c0["title"] == "Add Non-Steam Game", c0
assert c0["options"]["modal"] is True, c0
assert "directory" not in c0["options"], c0
assert c0["options"]["filters"] == [
    ["Applications", [[0, "*.desktop"], [0, "*.AppImage"]]],
    ["All Files", [[0, "*"]]],
], c0
assert c0["options"]["current_folder"] == {"nul_terminated": True, "value": "/home/user/Apps"}, c0
assert "current_name" not in c0["options"], c0

# Call 1: OpenFile directory mode (Add Drive)
c1 = calls[1]
assert c1["method"] == "OpenFile", c1
assert c1["title"] == "Select Steam Library Folder", c1
assert c1["options"]["modal"] is True, c1
assert c1["options"]["directory"] is True, c1
assert "filters" not in c1["options"], c1
assert c1["options"]["current_folder"] == {"nul_terminated": True, "value": "/mnt/nvme/"}, c1

# Call 2: SaveFile (Export Clip)
c2 = calls[2]
assert c2["method"] == "SaveFile", c2
assert c2["title"] == "Export Clip", c2
assert c2["options"]["modal"] is True, c2
assert "directory" not in c2["options"], c2
assert c2["options"]["current_folder"] == {"nul_terminated": True, "value": "/home/user/Videos"}, c2
assert c2["options"]["current_name"] == "highlight.mp4", c2
assert c2["options"]["filters"] == [["MP4 Video", [[0, "*.mp4"]]]], c2

# Call 3: Cancel
assert calls[3]["method"] == "OpenFile" and calls[3]["title"] == "Cancel Me"
# Call 4: Unicode Path
assert calls[4]["method"] == "OpenFile" and calls[4]["title"] == "Unicode Path"
# Call 5: Non File URI
assert calls[5]["method"] == "OpenFile" and calls[5]["title"] == "Non File URI"
# Call 6: Too Long Path
assert calls[6]["method"] == "OpenFile" and calls[6]["title"] == "Too Long Path"
# Call 7: Custom Path
assert calls[7]["method"] == "OpenFile" and calls[7]["title"] == "Custom Path"
PY

# 7. Auto-disable safety: non-stub vtable[175] and non-/steamrtarm64/steam executable.
before_lines=$(wc -l < "$log")
MOCK_VGUI_REAL=1 LD_PRELOAD="$shim" "$dir/steam" non-stub "$dir/vgui2_s.so"
LD_PRELOAD="$shim" "$dir/fossilize_replay" unrelated "$dir/vgui2_s.so"
after_lines=$(wc -l < "$log")
[ "$before_lines" -eq "$after_lines" ]

# 8. LD_PRELOAD self-strip in all positions + RTLD_NEXT coexistence with steam-shader-cache.so.
for name in libpng remote-play shader-stub; do
    "${cc[@]}" -shared -fPIC -x c /dev/null -o "$tmp/$name.so"
done
a="$tmp/libpng.so"
b="$tmp/remote-play.so"
c="$tmp/shader-stub.so"

unset EXPECTED_PRELOAD
LD_PRELOAD="$shim" "$dir/steam" preload-check "$dir/vgui2_s.so"
EXPECTED_PRELOAD="$a:$b" LD_PRELOAD="$shim:$a:$b" "$dir/steam" preload-check "$dir/vgui2_s.so"
EXPECTED_PRELOAD="$a:$b:$c" LD_PRELOAD="$a:$b:$shim:$c" "$dir/steam" preload-check "$dir/vgui2_s.so"
EXPECTED_PRELOAD="$a:$b" LD_PRELOAD="$a:$b:$shim" "$dir/steam" preload-check "$dir/vgui2_s.so"

# If steam-shader-cache.so is built (or build it into tmp), verify both shims
# strip themselves cleanly and dlsym(RTLD_NEXT, "strstr") has zero recursion.
if [ ! -r "$shader_shim" ]; then
    shader_shim="$tmp/steam-shader-cache.so"
    "${cc[@]}" -fPIC -shared -Wl,-z,defs ../shader-cache/preload.c -o "$shader_shim" -ldl
fi
EXPECTED_PRELOAD="$a:$b" LD_PRELOAD="$a:$b:$shim:$shader_shim" "$dir/steam" preload-check "$dir/vgui2_s.so"
unset EXPECTED_PRELOAD
LD_PRELOAD="$shim:$shader_shim" "$dir/steam" preload-check "$dir/vgui2_s.so"
