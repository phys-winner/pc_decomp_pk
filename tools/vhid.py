#!/usr/bin/env python3
"""Virtual HID keyboard, mouse and gamepad on an Android device, for input tests.

The devices are made with the system's `hid` shell command (frameworks/base/cmds/hid, a uhid
client that runs as the shell user, no root). They behave as real USB devices: the kernel's
hid-input turns them into evdev nodes, Android's InputReader sees an external keyboard, a mouse
and a gamepad (Generic.kl). The devices exist while this process holds the `hid` session.

    python tools/vhid.py -s SERIAL script.txt     # run a script
    python tools/vhid.py -s SERIAL -               # commands from stdin
    python tools/vhid.py -s SERIAL --listen 7650   # keep the devices; lines over TCP 127.0.0.1
    python tools/vhid.py --send 7650 "key esc"     # one line to a listening session

Script lines (# comments):
    wait 0.5                  seconds
    key a / key esc / key f1  press and release (names below)
    down lshift / up lshift   hold / release a key
    type hello                letters and digits
    move 30 -10               mouse counts (split into -127..127 reports)
    click left|right|middle   press and release a mouse button
    press left / release left
    wheel 1 / wheel -1        wheel detents
    pad a|b|x|y|lb|rb|lt|rt|back|start|ls|rs|up|down|left|right  press and release
    padhold a / padrelease a
    stick left 0 1            left or right stick, x y in -1..1 (y up is +1)
    trigger lt 1              0..1
    neutral                   everything on the pad released and centred
"""
import argparse
import json
import subprocess
import sys
import time

KEYBOARD = [
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x06, 0x75, 0x08,
    0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,
]
MOUSE = [
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03,
    0x81, 0x06, 0xC0, 0xC0,
]
# 15 buttons (hid-input: BTN_A, B, C, X, Y, Z, TL, TR, TL2, TR2, SELECT, START, MODE, THUMBL,
# THUMBR), a hat, X/Y (left stick), Z/Rz (right stick, Generic.kl), Brake/Gas (left/right trigger).
GAMEPAD = [
    0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0F, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0F, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42, 0x65, 0x00, 0x75, 0x04, 0x95, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0x05, 0x02, 0x09, 0xC5, 0x09, 0xC4, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02,
    0x81, 0x02,
    0xC0,
]

KEYS = {"enter": 0x28, "esc": 0x29, "escape": 0x29, "backspace": 0x2A, "tab": 0x2B, "space": 0x2C,
        "minus": 0x2D, "equal": 0x2E, "grave": 0x35, "capslock": 0x39, "right": 0x4F, "left": 0x50,
        "down": 0x51, "up": 0x52, "insert": 0x49, "home": 0x4A, "pageup": 0x4B, "delete": 0x4C,
        "end": 0x4D, "pagedown": 0x4E}
for i, c in enumerate("abcdefghijklmnopqrstuvwxyz"):
    KEYS[c] = 0x04 + i
for i, c in enumerate("1234567890"):
    KEYS[c] = 0x1E + i
for i in range(12):
    KEYS["f%d" % (i + 1)] = 0x3A + i
MODIFIERS = {"lctrl": 0, "lshift": 1, "lalt": 2, "lmeta": 3, "rctrl": 4, "rshift": 5, "ralt": 6, "rmeta": 7}
MOUSE_BUTTONS = {"left": 1, "right": 2, "middle": 4, "back": 8, "forward": 16}
PAD_BUTTONS = {"a": 0, "b": 1, "x": 3, "y": 4, "lb": 6, "rb": 7, "l2": 8, "r2": 9, "back": 10,
               "select": 10, "start": 11, "mode": 12, "ls": 13, "rs": 14}
HATS = {"up": 0, "right": 2, "down": 4, "left": 6}


class VirtualHid:
    def __init__(self, serial, devices=("keyboard", "mouse", "gamepad")):
        cmd = ["adb"] + (["-s", serial] if serial else []) + ["shell", "hid", "-"]
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
        self.keys, self.mods, self.buttons = [], 0, 0
        self.pad_buttons, self.hat = 0, 0x0F
        self.axes = {"lx": 0.0, "ly": 0.0, "rx": 0.0, "ry": 0.0, "lt": 0.0, "rt": 0.0}
        names = {"keyboard": ("Virtual Test Keyboard", 0x1209, 0x0001, KEYBOARD),
                 "mouse": ("Virtual Test Mouse", 0x1209, 0x0002, MOUSE),
                 "gamepad": ("Virtual Test Gamepad", 0x1209, 0x0003, GAMEPAD)}
        self.ids = {}
        for n, kind in enumerate(devices, 1):
            name, vid, pid, descriptor = names[kind]
            self.ids[kind] = n
            self.send({"id": n, "command": "register", "name": name, "vid": vid, "pid": pid,
                       "bus": "usb", "descriptor": descriptor})
        time.sleep(1.5)  # the input stack adds the devices

    def send(self, obj):
        self.proc.stdin.write((json.dumps(obj) + "\n").encode())
        self.proc.stdin.flush()

    def report(self, kind, data):
        self.send({"id": self.ids[kind], "command": "report", "report": [int(b) & 0xFF for b in data]})

    # keyboard
    def _kb(self):
        self.report("keyboard", [self.mods, 0] + (self.keys + [0] * 6)[:6])

    def key_down(self, name):
        if name in MODIFIERS:
            self.mods |= 1 << MODIFIERS[name]
        elif KEYS[name] not in self.keys:
            self.keys.append(KEYS[name])
        self._kb()

    def key_up(self, name):
        if name in MODIFIERS:
            self.mods &= ~(1 << MODIFIERS[name])
        elif KEYS[name] in self.keys:
            self.keys.remove(KEYS[name])
        self._kb()

    def key(self, name, hold=0.08):
        self.key_down(name)
        time.sleep(hold)
        self.key_up(name)

    # mouse
    def mouse(self, dx=0, dy=0, wheel=0):
        while True:
            sx, sy = max(-127, min(127, dx)), max(-127, min(127, dy))
            self.report("mouse", [self.buttons, sx, sy, wheel])
            dx, dy, wheel = dx - sx, dy - sy, 0
            if not dx and not dy:
                break
            time.sleep(0.008)

    def press(self, button):
        self.buttons |= MOUSE_BUTTONS[button]
        self.mouse()

    def release(self, button):
        self.buttons &= ~MOUSE_BUTTONS[button]
        self.mouse()

    def click(self, button="left", hold=0.08):
        self.press(button)
        time.sleep(hold)
        self.release(button)

    # gamepad
    def _pad(self):
        a = self.axes
        def u8(v, invert=False):
            v = max(-1.0, min(1.0, -v if invert else v))
            return int(round((v + 1) * 127.5))
        self.report("gamepad", [self.pad_buttons & 0xFF, (self.pad_buttons >> 8) & 0x7F, self.hat,
                                u8(a["lx"]), u8(a["ly"], True), u8(a["rx"]), u8(a["ry"], True),
                                int(round(a["lt"] * 255)), int(round(a["rt"] * 255))])

    def pad_down(self, name):
        if name in HATS:
            self.hat = HATS[name]
        elif name in ("lt", "rt"):
            self.axes[name] = 1.0
        else:
            self.pad_buttons |= 1 << PAD_BUTTONS[name]
        self._pad()

    def pad_up(self, name):
        if name in HATS:
            self.hat = 0x0F
        elif name in ("lt", "rt"):
            self.axes[name] = 0.0
        else:
            self.pad_buttons &= ~(1 << PAD_BUTTONS[name])
        self._pad()

    def pad(self, name, hold=0.1):
        self.pad_down(name)
        time.sleep(hold)
        self.pad_up(name)

    def stick(self, side, x, y):
        k = "l" if side.startswith("l") else "r"
        self.axes[k + "x"], self.axes[k + "y"] = float(x), float(y)
        self._pad()

    def trigger(self, side, value):
        self.axes[side] = float(value)
        self._pad()

    def neutral(self):
        self.pad_buttons, self.hat = 0, 0x0F
        for k in self.axes:
            self.axes[k] = 0.0
        self._pad()

    def close(self):
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        self.proc.wait(timeout=10)

    def run(self, line):
        parts = line.split("#", 1)[0].split()
        if not parts:
            return
        c, args = parts[0], parts[1:]
        if c == "wait": time.sleep(float(args[0]))
        elif c == "key": self.key(args[0], float(args[1]) if len(args) > 1 else 0.08)
        elif c == "down": self.key_down(args[0])
        elif c == "up": self.key_up(args[0])
        elif c == "type":
            for ch in args[0]:
                self.key(ch)
                time.sleep(0.05)
        elif c == "move": self.mouse(int(args[0]), int(args[1]))
        elif c == "click": self.click(args[0] if args else "left")
        elif c == "press": self.press(args[0])
        elif c == "release": self.release(args[0])
        elif c == "wheel": self.mouse(wheel=int(args[0]))
        elif c == "pad": self.pad(args[0], float(args[1]) if len(args) > 1 else 0.1)
        elif c == "padhold": self.pad_down(args[0])
        elif c == "padrelease": self.pad_up(args[0])
        elif c == "stick": self.stick(args[0], args[1], args[2])
        elif c == "trigger": self.trigger(args[0], args[1])
        elif c == "neutral": self.neutral()
        else: raise SystemExit("unknown command: " + line)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-s", "--serial")
    ap.add_argument("--devices", default="keyboard,mouse,gamepad")
    ap.add_argument("--listen", type=int, help="serve lines on 127.0.0.1:PORT until 'quit'")
    ap.add_argument("--send", type=int, help="send the script argument as lines to 127.0.0.1:PORT")
    ap.add_argument("script", nargs="?", default="-")
    a = ap.parse_args()
    if a.send:
        import socket
        with socket.create_connection(("127.0.0.1", a.send)) as c:
            c.sendall((a.script.replace(";", chr(10)) + chr(10)).encode())
            c.shutdown(socket.SHUT_WR)
            print(c.recv(4096).decode().strip())
        return
    hid = VirtualHid(a.serial, tuple(a.devices.split(",")))
    try:
        if a.listen:
            import socket
            server = socket.create_server(("127.0.0.1", a.listen))
            print("listening", a.listen, flush=True)
            while True:
                conn, _ = server.accept()
                with conn:
                    data = b""
                    while True:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        data += chunk
                    stop = False
                    for line in data.decode().splitlines():
                        if line.strip() == "quit":
                            stop = True
                            break
                        hid.run(line)
                    conn.sendall(b"ok" + bytes([10]))
                    if stop:
                        break
        else:
            src = sys.stdin if a.script == "-" else open(a.script, encoding="utf-8")
            for line in src:
                hid.run(line)
    finally:
        hid.close()


if __name__ == "__main__":
    main()
