#!/usr/bin/env python3
"""Live diagram of the oarlock hall-effect angle.

Place the oarlock pin on the center mark. The oar drawn on the circle
follows the MA600 reading as the lock is swiveled.

    python3 sensors/oarlock/calibration/encoder.py
"""

from __future__ import annotations

import math
import os
import pty
import re
import select
import shutil
import signal
import subprocess
import sys
from pathlib import Path

import matplotlib.pyplot as plt
from matplotlib.animation import FuncAnimation
from matplotlib.patches import Circle, Polygon

OARLOCK = Path(__file__).resolve().parents[1]
BAUD = "115200"
ANGLE_RE = re.compile(r"Angle \(deg\):\s*(-?\d+(?:\.\d+)?)")


def pio_command() -> list[str]:
    pio = shutil.which("pio")
    if pio is None:
        bundled = Path.home() / ".platformio" / "penv" / "bin" / "pio"
        if bundled.is_file():
            pio = str(bundled)
    if pio is None:
        sys.exit("pio was not found. Install PlatformIO or add it to PATH.")
    return [
        pio,
        "device",
        "monitor",
        "--quiet",
        "--baud",
        BAUD,
        "--filter",
        "direct",
    ]


def angle_from_line(line: str) -> float | None:
    match = ANGLE_RE.search(line)
    if match is None:
        return None
    return float(match.group(1)) % 360.0


def oar_point(degrees: float, radius: float) -> tuple[float, float]:
    """0 degrees is straight up. Clockwise swivel moves clockwise on the diagram."""
    radians = math.radians(degrees)
    return radius * math.sin(radians), radius * math.cos(radians)


def blade_corners(degrees: float) -> list[tuple[float, float]]:
    radians = math.radians(degrees)
    forward = (math.sin(radians), math.cos(radians))
    side = (forward[1], -forward[0])
    center = oar_point(degrees, 0.82)
    corners = []
    for along, across in ((0.14, 0.07), (0.14, -0.07), (-0.08, -0.05), (-0.08, 0.05)):
        corners.append(
            (
                center[0] + along * forward[0] + across * side[0],
                center[1] + along * forward[1] + across * side[1],
            )
        )
    return corners


class EncoderDiagram:
    def __init__(self) -> None:
        self.angle: float | None = None
        self.fig, self.ax = plt.subplots(figsize=(8, 8))
        self.fig.canvas.manager.set_window_title("Oarlock angle")
        self.ax.set_aspect("equal")
        self.ax.set_xlim(-1.35, 1.35)
        self.ax.set_ylim(-1.35, 1.35)
        self.ax.axis("off")
        self.fig.patch.set_facecolor("#ffffff")

        self.ax.add_patch(Circle((0, 0), 1.0, fill=False, edgecolor="#111111", linewidth=2))
        for mark in range(0, 360, 30):
            inner = 0.94 if mark % 90 else 0.88
            x0, y0 = oar_point(mark, inner)
            x1, y1 = oar_point(mark, 1.0)
            self.ax.plot([x0, x1], [y0, y1], color="#111111", linewidth=1.4 if mark % 90 else 0.8)
            label_x, label_y = oar_point(mark, 1.14)
            self.ax.text(label_x, label_y, f"{mark}", ha="center", va="center", fontsize=11, color="#111111")

        self.oar_line, = self.ax.plot([], [], color="#2f6bff", linewidth=6, solid_capstyle="round")
        self.blade = Polygon([[0, 0], [0, 0], [0, 0], [0, 0]], closed=True, facecolor="#2f6bff", edgecolor="#111111", linewidth=1)
        self.ax.add_patch(self.blade)
        self.center_ring = Circle((0, 0), 0.045, fill=False, edgecolor="#be123c", linewidth=2.5)
        self.center_dot = Circle((0, 0), 0.012, facecolor="#be123c", edgecolor="#be123c")
        self.ax.add_patch(self.center_ring)
        self.ax.add_patch(self.center_dot)
        self.ax.plot([-0.08, 0.08], [0, 0], color="#be123c", linewidth=1)
        self.ax.plot([0, 0], [-0.08, 0.08], color="#be123c", linewidth=1)
        self.ax.text(0, -0.16, "pin", ha="center", va="center", fontsize=12, color="#be123c")
        self.readout = self.ax.text(
            0,
            -1.28,
            "waiting for angle",
            ha="center",
            va="center",
            fontsize=16,
            color="#111111",
        )
        self.fig.tight_layout()

    def update(self, _frame: int):
        if self.angle is None:
            self.oar_line.set_data([], [])
            self.blade.set_visible(False)
            return (self.oar_line, self.blade, self.readout)
        tip_x, tip_y = oar_point(self.angle, 0.72)
        self.oar_line.set_data([0, tip_x], [0, tip_y])
        self.blade.set_visible(True)
        self.blade.set_xy(blade_corners(self.angle))
        self.readout.set_text(f"{self.angle:.1f}°")
        return (self.oar_line, self.blade, self.readout)


def main() -> None:
    diagram = EncoderDiagram()
    master, slave = pty.openpty()
    monitor = subprocess.Popen(
        pio_command(),
        cwd=OARLOCK,
        stdin=slave,
        stdout=slave,
        stderr=slave,
        start_new_session=True,
    )
    os.close(slave)
    print("Reading the oarlock angle. Place the pin on the center mark.", flush=True)

    pending = b""

    def refresh(_frame: int):
        nonlocal pending
        if monitor.poll() is not None:
            return diagram.update(_frame)
        ready, _, _ = select.select([master], [], [], 0)
        if not ready:
            return diagram.update(_frame)
        try:
            chunk = os.read(master, 4096)
        except OSError:
            return diagram.update(_frame)
        pending += chunk
        while b"\n" in pending:
            raw_line, pending = pending.split(b"\n", 1)
            line = raw_line.decode("utf-8", errors="replace")
            print(line, flush=True)
            angle = angle_from_line(line)
            if angle is not None:
                diagram.angle = angle
        return diagram.update(_frame)

    closed = False

    def stop(_event=None) -> None:
        nonlocal closed
        if closed:
            return
        closed = True
        if monitor.poll() is None:
            os.killpg(monitor.pid, signal.SIGKILL)
            try:
                monitor.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass
        os.close(master)

    diagram.fig.canvas.mpl_connect("close_event", stop)
    animation = FuncAnimation(diagram.fig, refresh, interval=50, cache_frame_data=False)
    try:
        plt.show()
    finally:
        stop()
        del animation


if __name__ == "__main__":
    main()
