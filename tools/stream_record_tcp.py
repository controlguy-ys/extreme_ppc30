#!/usr/bin/env python3
"""Record the 4PPC30 TCP :5901 indexed DOOM frame stream to MP4."""

from __future__ import annotations

import argparse
import shutil
import socket
import struct
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

import numpy as np

HDR_FMT = "<IIIIHHHHiiiiiIhhhhII"
HDR_SIZE = 64
PAL_SIZE = 1024
PIX_SIZE = 64000
FRAME_BYTES = HDR_SIZE + PAL_SIZE + PIX_SIZE
MAGIC = 0x314D4F44
LCD_W = 1024
LCD_H = 600


@dataclass
class FramePacket:
    frame_no: int
    clock_ms: int
    last_frame_us: int
    fps: int
    flags: int
    gamestate: int
    episode: int
    gamemap: int
    health: int
    ammo: int
    killcount: int
    pal_rgb: np.ndarray
    indexed: np.ndarray


class DoomTcpClient:
    def __init__(self, host: str, port: int = 5901, timeout: float = 10.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 524288)
        self.sock.settimeout(timeout)
        self.rx_buf = bytearray()

    def close(self) -> None:
        try:
            self.sock.sendall(bytes((3, 0)))
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass

    def recv_frame(self) -> FramePacket:
        while True:
            while len(self.rx_buf) < FRAME_BYTES:
                chunk = self.sock.recv(max(65536, FRAME_BYTES - len(self.rx_buf)))
                if not chunk:
                    raise RuntimeError("TCP stream closed by target")
                self.rx_buf.extend(chunk)
            magic = struct.unpack_from("<I", self.rx_buf, 0)[0]
            if magic != MAGIC:
                pos = self.rx_buf.find(struct.pack("<I", MAGIC), 1)
                if pos == -1:
                    self.rx_buf.clear()
                else:
                    del self.rx_buf[:pos]
                continue
            raw = bytes(self.rx_buf[:FRAME_BYTES])
            del self.rx_buf[:FRAME_BYTES]
            hdr = struct.unpack_from(HDR_FMT, raw, 0)
            pal_u32 = np.frombuffer(raw, dtype="<u4", count=256, offset=HDR_SIZE)
            pal_rgb = np.empty((256, 3), dtype=np.uint8)
            pal_rgb[:, 0] = (pal_u32 >> 16) & 0xFF
            pal_rgb[:, 1] = (pal_u32 >> 8) & 0xFF
            pal_rgb[:, 2] = pal_u32 & 0xFF
            indexed = np.frombuffer(raw, dtype=np.uint8, count=PIX_SIZE, offset=HDR_SIZE + PAL_SIZE).reshape(200, 320).copy()
            return FramePacket(
                frame_no=hdr[1],
                clock_ms=hdr[2],
                last_frame_us=hdr[3],
                fps=hdr[4],
                flags=hdr[7],
                gamestate=hdr[8],
                episode=hdr[9],
                gamemap=hdr[10],
                health=hdr[14],
                ammo=hdr[16],
                killcount=hdr[17],
                pal_rgb=pal_rgb,
                indexed=indexed,
            )


def render_frame_rgb(pkt: FramePacket) -> np.ndarray:
    canvas = np.zeros((LCD_H, LCD_W, 3), dtype=np.uint8)
    rgb = pkt.pal_rgb[pkt.indexed]
    canvas[:, 32:992, :] = np.repeat(np.repeat(rgb, 3, axis=0), 3, axis=1)
    return canvas


def main() -> int:
    ap = argparse.ArgumentParser(description="Record TCP :5901 DOOM stream from 4PPC30 to MP4")
    ap.add_argument("--host", default="192.168.10.30")
    ap.add_argument("--port", type=int, default=5901)
    ap.add_argument("--seconds", type=float, default=15.0)
    ap.add_argument("--fps", type=int, default=25)
    ap.add_argument("--out", default="capture_doom.mp4")
    args = ap.parse_args()

    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        print("ffmpeg not found on PATH", file=sys.stderr)
        return 1

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        ffmpeg, "-y",
        "-f", "rawvideo",
        "-pix_fmt", "rgb24",
        "-s", f"{LCD_W}x{LCD_H}",
        "-r", str(args.fps),
        "-i", "-",
        "-c:v", "libx264",
        "-pix_fmt", "yuv420p",
        "-crf", "20",
        str(out_path),
    ]
    client = DoomTcpClient(args.host, args.port)
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    frames = 0
    t0 = time.monotonic()
    try:
        assert proc.stdin is not None
        while (time.monotonic() - t0) < args.seconds:
            pkt = client.recv_frame()
            proc.stdin.write(render_frame_rgb(pkt).tobytes())
            frames += 1
        proc.stdin.close()
        proc.wait(timeout=15)
        elapsed = time.monotonic() - t0
        print(f"Saved {frames} frames in {elapsed:.2f}s ({frames / max(elapsed, 1e-6):.2f} fps) -> {out_path}")
        return 0
    finally:
        client.close()
        if proc.poll() is None:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
