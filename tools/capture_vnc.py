#!/usr/bin/env python3
"""Minimal pure-Python RFB/VNC client for B&R 4PPC30 / ARsim verification.

Supports RFB 3.3/3.7/3.8, None auth, Raw (0), CopyRect (1), Hextile (5),
and DesktopSize (-223) encodings for 16-bit and 32-bit TrueColor formats.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import socket
import struct
import sys
import time
from pathlib import Path
from typing import Optional

from PIL import Image

KEYSYM_MAP = {
    "enter": 0xFF0D,
    "return": 0xFF0D,
    "esc": 0xFF1B,
    "escape": 0xFF1B,
    "space": 0x0020,
    "tab": 0xFF09,
    "backspace": 0xFF08,
    "up": 0xFF52,
    "down": 0xFF54,
    "left": 0xFF51,
    "right": 0xFF53,
    "ctrl": 0xFFE3,
    "lctrl": 0xFFE3,
    "rctrl": 0xFFE4,
    "alt": 0xFFE9,
    "shift": 0xFFE1,
    "f1": 0xFFBE,
    "y": 0x0079,
    "n": 0x006E,
}


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed with {len(buf)}/{n} bytes read")
        buf.extend(chunk)
    return bytes(buf)


def parse_pixel_format(data: bytes) -> dict:
    bpp, depth, big_endian, true_color, r_max, g_max, b_max, r_shift, g_shift, b_shift = struct.unpack(
        "!BBBBHHHBBBxxx", data
    )
    return {
        "bpp": bpp,
        "depth": depth,
        "big_endian": bool(big_endian),
        "true_color": bool(true_color),
        "r_max": r_max,
        "g_max": g_max,
        "b_max": b_max,
        "r_shift": r_shift,
        "g_shift": g_shift,
        "b_shift": b_shift,
    }


def pack_pixel_format(pf: dict) -> bytes:
    return struct.pack(
        "!BBBBHHHBBBxxx",
        pf["bpp"],
        pf["depth"],
        1 if pf["big_endian"] else 0,
        1 if pf["true_color"] else 0,
        pf["r_max"],
        pf["g_max"],
        pf["b_max"],
        pf["r_shift"],
        pf["g_shift"],
        pf["b_shift"],
    )


def scale_channel(val: int, max_val: int) -> int:
    if max_val <= 0:
        return 0
    if max_val == 255:
        return val & 0xFF
    return (val * 255 + (max_val // 2)) // max_val


def decode_pixel_bytes(raw: bytes, pf: dict) -> tuple[int, int, int]:
    bpp_bytes = pf["bpp"] // 8
    endian = ">" if pf["big_endian"] else "<"
    if bpp_bytes == 4:
        px = struct.unpack(endian + "I", raw)[0]
    elif bpp_bytes == 2:
        px = struct.unpack(endian + "H", raw)[0]
    elif bpp_bytes == 1:
        px = raw[0]
    else:
        raise ValueError(f"Unsupported bpp: {pf['bpp']}")
    return (
        scale_channel((px >> pf["r_shift"]) & pf["r_max"], pf["r_max"]),
        scale_channel((px >> pf["g_shift"]) & pf["g_max"], pf["g_max"]),
        scale_channel((px >> pf["b_shift"]) & pf["b_max"], pf["b_max"]),
    )


def convert_raw_rect_to_rgb(raw: bytes, w: int, h: int, pf: dict) -> bytes:
    bpp_bytes = pf["bpp"] // 8
    expected = w * h * bpp_bytes
    if len(raw) != expected:
        raise ValueError(f"Expected {expected} raw bytes for {w}x{h}@{pf['bpp']}bpp, got {len(raw)}")
    out = bytearray(w * h * 3)
    endian = ">" if pf["big_endian"] else "<"
    r_max, g_max, b_max = pf["r_max"], pf["g_max"], pf["b_max"]
    r_sh, g_sh, b_sh = pf["r_shift"], pf["g_shift"], pf["b_shift"]

    if bpp_bytes == 4:
        pixels = struct.unpack(f"{endian}{w * h}I", raw)
        oi = 0
        if r_max == 255 and g_max == 255 and b_max == 255:
            for px in pixels:
                out[oi] = (px >> r_sh) & 0xFF
                out[oi + 1] = (px >> g_sh) & 0xFF
                out[oi + 2] = (px >> b_sh) & 0xFF
                oi += 3
        else:
            for px in pixels:
                out[oi] = scale_channel((px >> r_sh) & r_max, r_max)
                out[oi + 1] = scale_channel((px >> g_sh) & g_max, g_max)
                out[oi + 2] = scale_channel((px >> b_sh) & b_max, b_max)
                oi += 3
    elif bpp_bytes == 2:
        pixels = struct.unpack(f"{endian}{w * h}H", raw)
        r_lut = [scale_channel(i, r_max) for i in range(r_max + 1)]
        g_lut = [scale_channel(i, g_max) for i in range(g_max + 1)]
        b_lut = [scale_channel(i, b_max) for i in range(b_max + 1)]
        oi = 0
        for px in pixels:
            out[oi] = r_lut[(px >> r_sh) & r_max]
            out[oi + 1] = g_lut[(px >> g_sh) & g_max]
            out[oi + 2] = b_lut[(px >> b_sh) & b_max]
            oi += 3
    else:
        raise ValueError(f"Unsupported bpp: {pf['bpp']}")
    return bytes(out)


class VncClient:
    def __init__(self, host: str, port: int = 5900, timeout: float = 10.0, pixel_mode: str = "native"):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.pixel_mode = pixel_mode
        self.sock: Optional[socket.socket] = None
        self.width = 0
        self.height = 0
        self.name = ""
        self.server_pf: dict = {}
        self.pf: dict = {}
        self.fb: Optional[Image.Image] = None
        self.version = ""
        self.encodings_seen: set[int] = set()

    def connect(self) -> None:
        self.sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        self.sock.settimeout(self.timeout)

        server_ver = recv_exact(self.sock, 12)
        self.version = server_ver.decode("ascii", errors="replace").strip()
        if server_ver.startswith(b"RFB 003.008"):
            client_ver, minor = b"RFB 003.008\n", 8
        elif server_ver.startswith(b"RFB 003.007"):
            client_ver, minor = b"RFB 003.007\n", 7
        else:
            client_ver, minor = b"RFB 003.003\n", 3
        self.sock.sendall(client_ver)

        if minor >= 7:
            num_types = recv_exact(self.sock, 1)[0]
            if num_types == 0:
                reason_len = struct.unpack("!I", recv_exact(self.sock, 4))[0]
                reason = recv_exact(self.sock, reason_len).decode("utf-8", errors="replace")
                raise RuntimeError(f"VNC security handshake failed: {reason}")
            sec_types = list(recv_exact(self.sock, num_types))
            if 1 not in sec_types:
                raise RuntimeError(f"VNC None auth (1) not offered; server offered {sec_types}")
            self.sock.sendall(bytes([1]))
            if minor >= 8:
                sec_result = struct.unpack("!I", recv_exact(self.sock, 4))[0]
                if sec_result != 0:
                    reason_len = struct.unpack("!I", recv_exact(self.sock, 4))[0]
                    reason = recv_exact(self.sock, reason_len).decode("utf-8", errors="replace")
                    raise RuntimeError(f"VNC auth rejected ({sec_result}): {reason}")
        else:
            sec_type = struct.unpack("!I", recv_exact(self.sock, 4))[0]
            if sec_type == 0:
                reason_len = struct.unpack("!I", recv_exact(self.sock, 4))[0]
                reason = recv_exact(self.sock, reason_len).decode("utf-8", errors="replace")
                raise RuntimeError(f"VNC 3.3 handshake failed: {reason}")
            if sec_type != 1:
                raise RuntimeError(f"VNC 3.3 unsupported security type: {sec_type}")

        self.sock.sendall(b"\x01")
        init_hdr = recv_exact(self.sock, 24)
        self.width, self.height = struct.unpack("!HH", init_hdr[:4])
        self.server_pf = parse_pixel_format(init_hdr[4:20])
        name_len = struct.unpack("!I", init_hdr[20:24])[0]
        self.name = recv_exact(self.sock, name_len).decode("utf-8", errors="replace")
        self.pf = dict(self.server_pf)
        self.fb = Image.new("RGB", (self.width, self.height), (0, 0, 0))

        if self.pixel_mode == "32":
            req_pf = {
                "bpp": 32, "depth": 24, "big_endian": False, "true_color": True,
                "r_max": 255, "g_max": 255, "b_max": 255,
                "r_shift": 16, "g_shift": 8, "b_shift": 0,
            }
            self.sock.sendall(struct.pack("!Bxxx", 0) + pack_pixel_format(req_pf))
            self.pf = req_pf
        elif self.pixel_mode == "16":
            req_pf = {
                "bpp": 16, "depth": 16, "big_endian": False, "true_color": True,
                "r_max": 31, "g_max": 63, "b_max": 31,
                "r_shift": 11, "g_shift": 5, "b_shift": 0,
            }
            self.sock.sendall(struct.pack("!Bxxx", 0) + pack_pixel_format(req_pf))
            self.pf = req_pf
        elif not self.pf["true_color"]:
            raise RuntimeError(f"Server pixel format is not true-color: {self.pf}")

        encs = [5, 1, 0, -223]
        self.sock.sendall(struct.pack("!BxH", 2, len(encs)) + struct.pack(f"!{len(encs)}i", *encs))

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.close()
            finally:
                self.sock = None

    def send_key(self, keysym: int, down: bool) -> None:
        assert self.sock is not None
        self.sock.sendall(struct.pack("!BBxxI", 4, 1 if down else 0, keysym))

    def tap_key(self, keysym: int, hold_ms: int = 120) -> None:
        self.send_key(keysym, True)
        time.sleep(hold_ms / 1000.0)
        self.send_key(keysym, False)

    def send_pointer(self, x: int, y: int, mask: int) -> None:
        assert self.sock is not None
        self.sock.sendall(struct.pack("!BBHH", 5, mask, x, y))

    def tap_pointer(self, x: int, y: int, hold_ms: int = 120) -> None:
        self.send_pointer(x, y, 1)
        time.sleep(hold_ms / 1000.0)
        self.send_pointer(x, y, 0)

    def drag_pointer(self, x0: int, y0: int, x1: int, y1: int, steps: int = 12, step_ms: int = 25) -> None:
        self.send_pointer(x0, y0, 1)
        for i in range(1, steps + 1):
            time.sleep(step_ms / 1000.0)
            nx = int(round(x0 + (x1 - x0) * i / steps))
            ny = int(round(y0 + (y1 - y0) * i / steps))
            self.send_pointer(nx, ny, 1)
        time.sleep(0.08)
        self.send_pointer(x1, y1, 0)

    def request_update(self, incremental: bool = False) -> None:
        assert self.sock is not None
        self.sock.sendall(struct.pack("!BBHHHH", 3, 1 if incremental else 0, 0, 0, self.width, self.height))

    def _fill_rect(self, x: int, y: int, w: int, h: int, color: tuple[int, int, int]) -> None:
        assert self.fb is not None
        self.fb.paste(color, (x, y, x + w, y + h))

    def _decode_hextile(self, rx: int, ry: int, rw: int, rh: int) -> None:
        assert self.sock is not None
        bpp_bytes = self.pf["bpp"] // 8
        bg = (0, 0, 0)
        fg = (0, 0, 0)
        for ty in range(ry, ry + rh, 16):
            th = min(16, ry + rh - ty)
            for tx in range(rx, rx + rw, 16):
                tw = min(16, rx + rw - tx)
                subenc = recv_exact(self.sock, 1)[0]
                if subenc & 0x01:
                    raw = recv_exact(self.sock, tw * th * bpp_bytes)
                    rgb = convert_raw_rect_to_rgb(raw, tw, th, self.pf)
                    assert self.fb is not None
                    self.fb.paste(Image.frombytes("RGB", (tw, th), rgb), (tx, ty))
                    continue
                if subenc & 0x02:
                    bg = decode_pixel_bytes(recv_exact(self.sock, bpp_bytes), self.pf)
                self._fill_rect(tx, ty, tw, th, bg)
                if subenc & 0x04:
                    fg = decode_pixel_bytes(recv_exact(self.sock, bpp_bytes), self.pf)
                if subenc & 0x08:
                    num_sub = recv_exact(self.sock, 1)[0]
                    colored = bool(subenc & 0x10)
                    for _ in range(num_sub):
                        color = decode_pixel_bytes(recv_exact(self.sock, bpp_bytes), self.pf) if colored else fg
                        xy, wh = recv_exact(self.sock, 2)
                        sx, sy = (xy >> 4) & 0x0F, xy & 0x0F
                        sw, sh = ((wh >> 4) & 0x0F) + 1, (wh & 0x0F) + 1
                        self._fill_rect(tx + sx, ty + sy, sw, sh, color)

    def read_messages(self, deadline: float, want_one_update: bool = False) -> int:
        assert self.sock is not None
        assert self.fb is not None
        updates = 0
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self.sock.settimeout(max(0.1, remaining))
            try:
                msg_type = recv_exact(self.sock, 1)[0]
            except (socket.timeout, TimeoutError):
                break
            if msg_type == 0:
                _pad, num_rects = struct.unpack("!BH", recv_exact(self.sock, 3))
                bpp_bytes = self.pf["bpp"] // 8
                for _ in range(num_rects):
                    rx, ry, rw, rh, enc = struct.unpack("!HHHHi", recv_exact(self.sock, 12))
                    self.encodings_seen.add(enc)
                    if enc == 0:
                        raw = recv_exact(self.sock, rw * rh * bpp_bytes)
                        rgb = convert_raw_rect_to_rgb(raw, rw, rh, self.pf)
                        self.fb.paste(Image.frombytes("RGB", (rw, rh), rgb), (rx, ry))
                    elif enc == 1:
                        src_x, src_y = struct.unpack("!HH", recv_exact(self.sock, 4))
                        self.fb.paste(self.fb.crop((src_x, src_y, src_x + rw, src_y + rh)), (rx, ry))
                    elif enc == 5:
                        self._decode_hextile(rx, ry, rw, rh)
                    elif enc == -223:
                        self.width, self.height = rw, rh
                        self.fb = Image.new("RGB", (self.width, self.height), (0, 0, 0))
                    else:
                        raise RuntimeError(f"Unsupported RFB encoding: {enc}")
                updates += 1
                if want_one_update:
                    break
            elif msg_type == 1:
                _pad, _first, count = struct.unpack("!BHH", recv_exact(self.sock, 5))
                recv_exact(self.sock, count * 6)
            elif msg_type == 2:
                pass
            elif msg_type == 3:
                _pad = recv_exact(self.sock, 3)
                length = struct.unpack("!I", recv_exact(self.sock, 4))[0]
                recv_exact(self.sock, length)
            else:
                raise RuntimeError(f"Unknown RFB server message type: {msg_type}")
        return updates

    def capture(self, incremental: bool = False, wait_s: float = 4.0) -> Image.Image:
        self.request_update(incremental=incremental)
        self.read_messages(time.monotonic() + wait_s, want_one_update=True)
        self.read_messages(time.monotonic() + 0.35, want_one_update=False)
        assert self.fb is not None
        return self.fb.copy()


def parse_keysym(token: str) -> int:
    key = token.strip().lower()
    if key in KEYSYM_MAP:
        return KEYSYM_MAP[key]
    if key.startswith("0x"):
        return int(key, 16)
    if len(key) == 1:
        return ord(key)
    raise ValueError(f"Unknown key name: {token}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Capture PNG screenshots from a B&R VNC server")
    ap.add_argument("--host", default="192.168.10.30")
    ap.add_argument("--port", type=int, default=5900)
    ap.add_argument("--out", required=True)
    ap.add_argument("--pixel-mode", choices=["native", "32", "16"], default="native")
    ap.add_argument("--wait-s", type=float, default=6.0)
    ap.add_argument("--tap", default="", help="Optional x,y touch tap")
    ap.add_argument("--keys", default="", help="Optional comma-separated keys to tap")
    ap.add_argument("--hold-ms", type=int, default=150)
    ap.add_argument("--settle-ms", type=int, default=900)
    args = ap.parse_args()

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    client = VncClient(args.host, args.port, pixel_mode=args.pixel_mode)
    try:
        client.connect()
        img = client.capture(incremental=False, wait_s=args.wait_s)
        if args.tap:
            x, y = [int(p.strip()) for p in args.tap.split(",")]
            client.tap_pointer(x, y, hold_ms=args.hold_ms)
            time.sleep(args.settle_ms / 1000.0)
            img = client.capture(incremental=False, wait_s=args.wait_s)
        if args.keys:
            for tok in args.keys.split(","):
                if tok.strip():
                    client.tap_key(parse_keysym(tok), hold_ms=args.hold_ms)
                    time.sleep(0.2)
            time.sleep(args.settle_ms / 1000.0)
            img = client.capture(incremental=False, wait_s=args.wait_s)
        img.save(out_path, format="PNG")
        digest = hashlib.sha256(img.tobytes()).hexdigest()
        print(json.dumps({
            "ok": True,
            "width": img.width,
            "height": img.height,
            "output": str(out_path),
            "sha256": digest,
        }, indent=2))
        return 0
    finally:
        client.close()


if __name__ == "__main__":
    sys.exit(main())
