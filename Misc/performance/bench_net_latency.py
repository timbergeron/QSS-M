"""Zero-instrumentation wire-level NetQuake latency benchmark for QSS-M.

Runs a real QSS-M dedicated server and QSS-M client connected through a local
transparent UDP proxy (with optional symmetric --rtt simulation). All timing is
captured outside the engine using time.perf_counter() on actual UDP datagrams
and Win32 keyboard (WM_KEYDOWN/WM_KEYUP), mouse-button
(WM_LBUTTONDOWN/WM_LBUTTONUP), or real raw mouse motion (SendInput INPUT_MOUSE
with --mouse-motion on an interactive desktop).

Metrics are intentionally separated:
  - send_dt_ms        : spacing between consecutive outgoing clc_move packets
  - key_to_wire_ms    : Win32 input (+attack or mouse flick) -> clc_move on wire
  - wire_to_srv_ms    : actual c2s sendto() to server -> next server snapshot
  - key_to_srv_ms     : total end-to-end input -> server tick execution
  - tap_wire_pct      : % of short button taps seen on the wire with button0=1
  - tap_srv_tick_pct  : % of short taps still active on the last clc_move before
                        the next server snapshot (traditional NQ overwrite risk)
  - moves_per_snap    : server snapshot distribution with 0 / 1 / 2+ client moves
  - snap_to_echo_ms   : server snapshot arrival -> client echo of svc_time / ackframe
  - rel_key_to_wire_ms: Win32 WM_KEYDOWN (reliable cmd) -> NETFLAG_DATA on wire
  - cpu_pct           : client process CPU % during measurement window only

Example:
    python Misc/performance/bench_net_latency.py ^
        --exe Windows\\VisualStudio\\Build-quakespasm\\x64\\Release\\quakespasm.exe ^
        --pak Windows\\VisualStudio\\id1\\pak0.pak ^
        --rtt 30 --warmup 10 --duration 10 --repeats 2 --out results.json
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import heapq
import json
import math
import os
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time


NETFLAG_DATA = 0x00010000
NETFLAG_ACK = 0x00020000
NETFLAG_UNRELIABLE = 0x00100000
NETFLAG_CTL = 0x80000000
NETFLAG_LENGTH_MASK = 0x0000FFFF

CCREP_ACCEPT = 0x81
CLC_MOVE = 3
CLCDP_ACKFRAME = 50
SVC_TIME = 7

WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
MK_LBUTTON = 0x0001
MAPVK_VK_TO_VSC = 0

INPUT_MOUSE = 0
MOUSEEVENTF_MOVE = 0x0001


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [
        ("dx", wintypes.LONG),
        ("dy", wintypes.LONG),
        ("mouseData", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ctypes.c_void_p),
    ]


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [
        ("wVk", wintypes.WORD),
        ("wScan", wintypes.WORD),
        ("dwFlags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ctypes.c_void_p),
    ]


class HARDWAREINPUT(ctypes.Structure):
    _fields_ = [
        ("uMsg", wintypes.DWORD),
        ("wParamL", wintypes.WORD),
        ("wParamH", wintypes.WORD),
    ]


class _INPUT_UNION(ctypes.Union):
    _fields_ = [("mi", MOUSEINPUT), ("ki", KEYBDINPUT), ("hi", HARDWAREINPUT)]


class INPUT(ctypes.Structure):
    _anonymous_ = ("u",)
    _fields_ = [("type", wintypes.DWORD), ("u", _INPUT_UNION)]


def stats_summary(values: list[float]) -> dict:
    if not values:
        return {"count": 0, "mean": 0.0, "stddev": 0.0, "min": 0.0, "p50": 0.0, "p95": 0.0, "p99": 0.0, "max": 0.0}
    s = sorted(values)
    n = len(s)
    mean = sum(s) / n
    var = sum((x - mean) ** 2 for x in s) / n
    return {
        "count": n,
        "mean": round(mean, 4),
        "stddev": round(math.sqrt(max(0.0, var)), 4),
        "min": round(s[0], 4),
        "p50": round(s[int(0.50 * (n - 1))], 4),
        "p95": round(s[int(0.95 * (n - 1))], 4),
        "p99": round(s[int(0.99 * (n - 1))], 4),
        "max": round(s[-1], 4),
    }


def find_window_for_pid(pid: int, timeout: float = 10.0) -> int:
    user32 = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def enum_proc(hwnd, _lparam):
        win_pid = wintypes.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(win_pid))
        if win_pid.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
            return False
        return True

    deadline = time.perf_counter() + timeout
    while time.perf_counter() < deadline:
        found.clear()
        user32.EnumWindows(enum_proc, 0)
        if found:
            return found[0]
        time.sleep(0.05)
    return 0


def focus_window_for_raw_mouse(hwnd: int) -> bool:
    user32 = ctypes.windll.user32
    kernel32 = ctypes.windll.kernel32
    SW_RESTORE = 9
    user32.ShowWindow(hwnd, SW_RESTORE)
    fg = user32.GetForegroundWindow()
    if not fg:
        return False
    fg_tid = user32.GetWindowThreadProcessId(fg, None)
    cur_tid = kernel32.GetCurrentThreadId()
    target_tid = user32.GetWindowThreadProcessId(hwnd, None)
    if fg_tid and fg_tid != cur_tid:
        user32.AttachThreadInput(fg_tid, cur_tid, True)
    if target_tid and target_tid != cur_tid:
        user32.AttachThreadInput(target_tid, cur_tid, True)
    user32.BringWindowToTop(hwnd)
    user32.SetForegroundWindow(hwnd)
    user32.SetActiveWindow(hwnd)
    user32.SetFocus(hwnd)
    if target_tid and target_tid != cur_tid:
        user32.AttachThreadInput(target_tid, cur_tid, False)
    if fg_tid and fg_tid != cur_tid:
        user32.AttachThreadInput(fg_tid, cur_tid, False)
    time.sleep(0.1)
    return user32.GetForegroundWindow() == hwnd


def post_key(hwnd: int, vk: int, down: bool) -> None:
    user32 = ctypes.windll.user32
    scancode = user32.MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)
    if down:
        lparam = 1 | (scancode << 16)
        user32.PostMessageW(hwnd, WM_KEYDOWN, vk, lparam)
    else:
        lparam = 1 | (scancode << 16) | (1 << 30) | (1 << 31)
        user32.PostMessageW(hwnd, WM_KEYUP, vk, lparam)


def post_mouse_left(hwnd: int, down: bool, x: int = 320, y: int = 240) -> None:
    user32 = ctypes.windll.user32
    lparam = (y << 16) | (x & 0xFFFF)
    if down:
        user32.PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lparam)
    else:
        user32.PostMessageW(hwnd, WM_LBUTTONUP, 0, lparam)


def send_raw_mouse_move(dx: int, dy: int = 0) -> None:
    user32 = ctypes.windll.user32
    inp = INPUT(type=INPUT_MOUSE)
    inp.mi = MOUSEINPUT(dx=dx, dy=dy, mouseData=0, dwFlags=MOUSEEVENTF_MOVE, time=0, dwExtraInfo=None)
    user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(INPUT))


def get_process_cpu_seconds(pid: int) -> float:
    kernel32 = ctypes.windll.kernel32
    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not handle:
        return 0.0
    try:
        c = wintypes.FILETIME()
        e = wintypes.FILETIME()
        k = wintypes.FILETIME()
        u = wintypes.FILETIME()
        if not kernel32.GetProcessTimes(handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u)):
            return 0.0
        kt = (k.dwHighDateTime << 32) | k.dwLowDateTime
        ut = (u.dwHighDateTime << 32) | u.dwLowDateTime
        return (kt + ut) * 1e-7
    finally:
        kernel32.CloseHandle(handle)


def parse_client_unreliable(payload: bytes, is_pext2: bool) -> tuple[list[int], float | None, int | None, int | None]:
    """Parse clcdp_ackframe(s) and clc_move from client->server unreliable payload.
    Returns (ackframes, echoed_mtime, buttons_mask, yaw_raw).
    """
    acks: list[int] = []
    pos = 0
    n = len(payload)
    while pos + 5 <= n and payload[pos] == CLCDP_ACKFRAME:
        ack = struct.unpack_from("<i", payload, pos + 1)[0]
        acks.append(ack)
        pos += 5

    if pos >= n or payload[pos] != CLC_MOVE:
        return acks, None, None, None

    rem = n - pos
    echoed_mtime: float | None = None
    buttons: int | None = None
    yaw_raw: int | None = None
    if is_pext2:
        # clc_move(1) + seq(2) + time(4) + pitch16(2) + yaw16(2) + roll16(2) + moves(6) + buttons(1 or 4) + impulse(1)
        if rem >= 21:
            echoed_mtime = struct.unpack_from("<f", payload, pos + 3)[0]
            yaw_raw = struct.unpack_from("<H", payload, pos + 9)[0]
            if rem == 21:
                buttons = payload[pos + 19]
            elif rem >= 24:
                buttons = struct.unpack_from("<I", payload, pos + 19)[0] & 0xFF
            else:
                buttons = payload[-2]
    else:
        # Classic NQ: clc_move(1) + mtime(4) + angles(3 or 6) + moves(6) + buttons(1) + impulse(1)
        if rem >= 19:
            echoed_mtime = struct.unpack_from("<f", payload, pos + 1)[0]
            yaw_raw = struct.unpack_from("<H", payload, pos + 7)[0]
            buttons = payload[-2]
        elif rem >= 16:
            echoed_mtime = struct.unpack_from("<f", payload, pos + 1)[0]
            yaw_raw = payload[pos + 6]
            buttons = payload[-2]
    return acks, echoed_mtime, buttons, yaw_raw


class NetQuakeProxy:
    """Transparent local UDP proxy recording wire timestamps (and optional
    symmetric RTT delay) between client and server."""

    def __init__(self, proxy_port: int, server_port: int, is_pext2: bool, rtt_ms: float = 0.0):
        self.proxy_port = proxy_port
        self.server_port = server_port
        self.is_pext2 = is_pext2
        self.one_way_sec = (rtt_ms * 0.5) / 1000.0

        self.cli_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.cli_sock.bind(("127.0.0.1", proxy_port))
        self.cli_sock.setblocking(False)

        self.srv_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.srv_sock.bind(("127.0.0.1", 0))
        self.srv_sock.setblocking(False)

        self.client_addr: tuple[str, int] | None = None
        self.stop_evt = threading.Event()
        self.lock = threading.Lock()
        # Heap entries: (due_ts, seq, direction, pkt, tag_press_ts)
        self.delay_heap: list[tuple[float, int, str, bytes, float | None]] = []
        self.heap_seq = 0

        self.measuring = False
        self.first_move_seen = False

        self.last_move_ts = 0.0
        self.send_dts: list[float] = []
        self.snap_dts: list[float] = []
        self.last_snap_ts = 0.0
        self.last_yaw: int | None = None

        # Snapshot -> echo tracking
        self.pending_nq_snaps: dict[float, float] = {}
        self.pending_pext2_snaps: dict[int, float] = {}
        self.snap_to_echo: list[float] = []

        # Server tick move counting & tap survival tracking (at actual server sendto)
        self.moves_since_last_snap = 0
        self.ticks_0 = 0
        self.ticks_1 = 0
        self.ticks_2plus = 0
        self.moves_per_snap_hist: list[int] = []
        self.last_move_buttons_in_tick = 0

        # Real Win32 key / mouse-button / mouse-motion tracking
        self.tap_active = False
        self.tap_is_mouse_move = False
        self.tap_base_yaw: int | None = None
        self.tap_press_ts = 0.0
        self.tap_delivered_press_ts = 0.0
        self.tap_srv_arrival_ts = 0.0
        self.tap_seen_on_wire = False
        self.tap_key_to_wire: list[float] = []
        self.tap_wire_to_srv: list[float] = []
        self.tap_key_to_srv: list[float] = []
        self.taps_total = 0
        self.taps_seen_wire = 0
        self.taps_survived_srv_tick = 0
        self.taps_overwritten_in_tick = 0
        self.tap_awaiting_tick_close = False

        # Reliable key press tracking
        self.rel_active = False
        self.rel_press_ts = 0.0
        self.rel_key_to_wire: list[float] = []

        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()

    def start_measuring(self) -> None:
        with self.lock:
            self.measuring = True
            self.last_move_ts = 0.0
            self.last_snap_ts = 0.0
            self.send_dts.clear()
            self.snap_dts.clear()
            self.pending_nq_snaps.clear()
            self.pending_pext2_snaps.clear()
            self.snap_to_echo.clear()
            self.moves_since_last_snap = 0
            self.ticks_0 = 0
            self.ticks_1 = 0
            self.ticks_2plus = 0
            self.moves_per_snap_hist.clear()
            self.last_move_buttons_in_tick = 0
            self.tap_active = False
            self.tap_is_mouse_move = False
            self.tap_seen_on_wire = False
            self.tap_awaiting_tick_close = False
            self.tap_key_to_wire.clear()
            self.tap_wire_to_srv.clear()
            self.tap_key_to_srv.clear()
            self.taps_total = 0
            self.taps_seen_wire = 0
            self.taps_survived_srv_tick = 0
            self.taps_overwritten_in_tick = 0
            self.rel_active = False
            self.rel_key_to_wire.clear()

    def stop_measuring(self) -> None:
        with self.lock:
            self.measuring = False

    def note_tap_press(self, ts: float, is_mouse_move: bool = False) -> None:
        with self.lock:
            if not self.measuring:
                return
            self.taps_total += 1
            self.tap_active = True
            self.tap_is_mouse_move = is_mouse_move
            self.tap_base_yaw = self.last_yaw
            self.tap_press_ts = ts
            self.tap_seen_on_wire = False

    def note_rel_press(self, ts: float) -> None:
        with self.lock:
            if not self.measuring:
                return
            self.rel_active = True
            self.rel_press_ts = ts

    def close(self) -> None:
        self.stop_evt.set()
        self.thread.join(timeout=2.0)
        self.cli_sock.close()
        self.srv_sock.close()

    def _rewrite_accept_port(self, data: bytes) -> bytes:
        if len(data) < 9:
            return data
        hdr = struct.unpack_from(">I", data, 0)[0]
        if (hdr & ~NETFLAG_LENGTH_MASK) != NETFLAG_CTL:
            return data
        if data[4] != CCREP_ACCEPT:
            return data
        port = struct.unpack_from("<i", data, 5)[0]
        if port != 0 and port != self.proxy_port:
            return data[:5] + struct.pack("<i", self.proxy_port) + data[9:]
        return data

    def _note_c2s_forwarded_to_server(self, data: bytes, delivered_now: float, tag_press_ts: float | None) -> None:
        """Called ONLY right after srv_sock.sendto() actually delivers the packet."""
        if len(data) < 8:
            return
        hdr, _seq = struct.unpack_from(">II", data, 0)
        flags = hdr & ~NETFLAG_LENGTH_MASK
        if not (flags & NETFLAG_UNRELIABLE):
            return
        _acks, _mtime0, buttons, _yaw = parse_client_unreliable(data[8:], self.is_pext2)
        if buttons is None:
            return
        with self.lock:
            if not self.measuring:
                return
            self.moves_since_last_snap += 1
            self.last_move_buttons_in_tick = buttons
            if tag_press_ts is not None:
                self.tap_delivered_press_ts = tag_press_ts
                self.tap_srv_arrival_ts = delivered_now
                self.tap_awaiting_tick_close = True

    def _handle_c2s(self, data: bytes, now: float) -> float | None:
        """Inspect outgoing c2s packet. Returns tap_press_ts if this packet carries
        the tracked tap/flick so server-delivery accounting attaches to this exact datagram."""
        if len(data) < 8:
            return None
        hdr, _seq = struct.unpack_from(">II", data, 0)
        flags = hdr & ~NETFLAG_LENGTH_MASK
        payload = data[8:]
        tag_press_ts: float | None = None

        if flags & NETFLAG_UNRELIABLE:
            acks, mtime0, buttons, yaw = parse_client_unreliable(payload, self.is_pext2)
            if buttons is not None:
                self.first_move_seen = True
                with self.lock:
                    if yaw is not None:
                        self.last_yaw = yaw
                    if not self.measuring:
                        return None
                    if self.last_move_ts > 0.0:
                        self.send_dts.append((now - self.last_move_ts) * 1000.0)
                    self.last_move_ts = now

                    if self.tap_active and not self.tap_seen_on_wire:
                        matched = (
                            (yaw is not None and self.tap_base_yaw is not None and yaw != self.tap_base_yaw)
                            if self.tap_is_mouse_move
                            else bool(buttons & 1)
                        )
                        if matched:
                            self.tap_key_to_wire.append((now - self.tap_press_ts) * 1000.0)
                            self.tap_seen_on_wire = True
                            self.taps_seen_wire += 1
                            self.tap_active = False
                            tag_press_ts = self.tap_press_ts

                    if self.is_pext2:
                        for a in acks:
                            snap_ts = self.pending_pext2_snaps.pop(a, None)
                            if snap_ts is not None:
                                self.snap_to_echo.append((now - snap_ts) * 1000.0)
                    elif mtime0 is not None:
                        snap_ts = self.pending_nq_snaps.pop(mtime0, None)
                        if snap_ts is not None:
                            self.snap_to_echo.append((now - snap_ts) * 1000.0)
                            self.pending_nq_snaps = {
                                k: v for k, v in self.pending_nq_snaps.items() if k > mtime0
                            }
        elif flags & NETFLAG_DATA:
            with self.lock:
                if self.measuring and self.rel_active:
                    self.rel_key_to_wire.append((now - self.rel_press_ts) * 1000.0)
                    self.rel_active = False
        return tag_press_ts

    def _handle_s2c(self, data: bytes, now: float) -> bytes:
        data = self._rewrite_accept_port(data)
        if len(data) < 8:
            return data
        hdr, seq = struct.unpack_from(">II", data, 0)
        flags = hdr & ~NETFLAG_LENGTH_MASK
        payload = data[8:]

        if flags & NETFLAG_UNRELIABLE:
            with self.lock:
                if not self.measuring:
                    return data
                if self.last_snap_ts > 0.0:
                    self.snap_dts.append((now - self.last_snap_ts) * 1000.0)
                    m = self.moves_since_last_snap
                    self.moves_per_snap_hist.append(m)
                    if m == 0:
                        self.ticks_0 += 1
                    elif m == 1:
                        self.ticks_1 += 1
                    else:
                        self.ticks_2plus += 1
                    # Only close after the tap packet was actually forwarded via sendto().
                    if self.tap_awaiting_tick_close:
                        self.tap_wire_to_srv.append((now - self.tap_srv_arrival_ts) * 1000.0)
                        self.tap_key_to_srv.append((now - self.tap_delivered_press_ts) * 1000.0)
                        if self.tap_is_mouse_move or (self.last_move_buttons_in_tick & 1):
                            self.taps_survived_srv_tick += 1
                        else:
                            self.taps_overwritten_in_tick += 1
                        self.tap_awaiting_tick_close = False
                self.last_snap_ts = now
                self.moves_since_last_snap = 0

                client_arrival = now + self.one_way_sec
                if self.is_pext2:
                    self.pending_pext2_snaps[seq] = client_arrival
                    if len(self.pending_pext2_snaps) > 256:
                        oldest = min(self.pending_pext2_snaps)
                        del self.pending_pext2_snaps[oldest]
                elif len(payload) >= 5 and payload[0] == SVC_TIME:
                    sv_time = struct.unpack_from("<f", payload, 1)[0]
                    if sv_time not in self.pending_nq_snaps:
                        self.pending_nq_snaps[sv_time] = client_arrival
        return data

    def _loop(self) -> None:
        srv_target = ("127.0.0.1", self.server_port)
        socks = [self.cli_sock, self.srv_sock]
        while not self.stop_evt.is_set():
            now = time.perf_counter()
            while self.delay_heap and self.delay_heap[0][0] <= now:
                _due, _seq, direction, pkt, tag_press_ts = heapq.heappop(self.delay_heap)
                if direction == "c2s":
                    self.srv_sock.sendto(pkt, srv_target)
                    self._note_c2s_forwarded_to_server(pkt, time.perf_counter(), tag_press_ts)
                elif self.client_addr is not None:
                    self.cli_sock.sendto(pkt, self.client_addr)

            timeout = 0.001
            if self.delay_heap:
                timeout = max(0.0, min(0.001, self.delay_heap[0][0] - now))

            try:
                r, _, _ = select.select(socks, [], [], timeout)
            except OSError:
                break
            for s in r:
                if s is self.cli_sock:
                    while True:
                        try:
                            data, addr = self.cli_sock.recvfrom(65535)
                        except BlockingIOError:
                            break
                        except OSError:
                            return
                        now = time.perf_counter()
                        self.client_addr = addr
                        tag_press_ts = self._handle_c2s(data, now)
                        if self.one_way_sec > 0.0:
                            self.heap_seq += 1
                            heapq.heappush(self.delay_heap, (now + self.one_way_sec, self.heap_seq, "c2s", data, tag_press_ts))
                        else:
                            self.srv_sock.sendto(data, srv_target)
                            self._note_c2s_forwarded_to_server(data, time.perf_counter(), tag_press_ts)
                else:
                    while True:
                        try:
                            data, _addr = self.srv_sock.recvfrom(65535)
                        except BlockingIOError:
                            break
                        except OSError:
                            return
                        now = time.perf_counter()
                        out = self._handle_s2c(data, now)
                        if self.client_addr is not None:
                            if self.one_way_sec > 0.0:
                                self.heap_seq += 1
                                heapq.heappush(self.delay_heap, (now + self.one_way_sec, self.heap_seq, "s2c", out, None))
                            else:
                                self.cli_sock.sendto(out, self.client_addr)

    def snapshot_results(self, wall_sec: float, cpu_pct: float) -> dict:
        with self.lock:
            netfps = (len(self.send_dts) + 1) / wall_sec if self.send_dts and wall_sec > 0 else 0.0
            tap_wire_pct = (100.0 * self.taps_seen_wire / self.taps_total) if self.taps_total else 0.0
            tap_surv_pct = (
                100.0 * self.taps_survived_srv_tick / self.taps_seen_wire
                if self.taps_seen_wire
                else 0.0
            )
            total_ticks = self.ticks_0 + self.ticks_1 + self.ticks_2plus
            missed_tick_pct = (100.0 * self.ticks_0 / total_ticks) if total_ticks else 0.0
            avg_moves = (
                sum(self.moves_per_snap_hist) / len(self.moves_per_snap_hist)
                if self.moves_per_snap_hist
                else 0.0
            )
            return {
                "wall_sec": round(wall_sec, 4),
                "effective_netfps": round(netfps, 2),
                "cpu_pct": round(cpu_pct, 2),
                "send_dt_ms": stats_summary(self.send_dts),
                "snap_dt_ms": stats_summary(self.snap_dts),
                "snap_to_echo_ms": stats_summary(self.snap_to_echo),
                "key_to_wire_ms": stats_summary(self.tap_key_to_wire),
                "wire_to_srv_ms": stats_summary(self.tap_wire_to_srv),
                "key_to_srv_ms": stats_summary(self.tap_key_to_srv),
                "rel_key_to_wire_ms": stats_summary(self.rel_key_to_wire),
                "moves_per_snap_avg": round(avg_moves, 3),
                "ticks_0": self.ticks_0,
                "ticks_1": self.ticks_1,
                "ticks_2plus": self.ticks_2plus,
                "missed_tick_pct": round(missed_tick_pct, 2),
                "taps_total": self.taps_total,
                "taps_seen_wire": self.taps_seen_wire,
                "tap_wire_pct": round(tap_wire_pct, 1),
                "taps_survived_srv_tick": self.taps_survived_srv_tick,
                "taps_overwritten_in_tick": self.taps_overwritten_in_tick,
                "tap_srv_tick_pct": round(tap_surv_pct, 1),
            }


def run_case(
    exe: Path,
    pak: Path,
    case: dict,
    warmup: float,
    duration: float,
    base_port: int,
    rtt_ms: float,
) -> dict:
    srv_port = base_port
    proxy_port = base_port + 1
    is_pext2 = not bool(case["nopext"])

    with tempfile.TemporaryDirectory(prefix="qssm-netbench-") as tmp:
        tmp_path = Path(tmp)
        srv_dir = tmp_path / "srv"
        cli_dir = tmp_path / "cli"
        (srv_dir / "id1").mkdir(parents=True)
        (cli_dir / "id1").mkdir(parents=True)
        shutil.copy2(pak, srv_dir / "id1" / "pak0.pak")
        shutil.copy2(pak, cli_dir / "id1" / "pak0.pak")

        ticrate = 1.0 / case["srv_hz"]
        (srv_dir / "id1" / "autoexec.cfg").write_text(
            f"sv_public 0\n"
            f"sv_protocol 15\n"
            f"sv_nqplayerphysics {case['nqphys']}\n"
            f"sys_ticrate {ticrate:.7f}\n"
            f"map start\n",
            encoding="ascii",
        )
        (cli_dir / "id1" / "quake.rc").write_text(
            "exec default.cfg\nexec autoexec.cfg\n",
            encoding="ascii",
        )
        (cli_dir / "id1" / "autoexec.cfg").write_text(
            f"vid_vsync {case.get('vsync', 0)}\n"
            f"cl_idlefps 0\n"
            f"cl_nopext {case['nopext']}\n"
            f"host_maxfps {case['maxfps']}\n"
            f"sys_throttle {case['sys_throttle']}\n"
            f"cl_lowlatency {case['lowlatency']}\n"
            f"sensitivity 5\n"
            f"bind f \"+attack\"\n"
            f"bind MOUSE1 \"+attack\"\n"
            f"bind g \"cmd benchping\"\n"
            f"connect 127.0.0.1:{proxy_port}\n",
            encoding="ascii",
        )

        proxy = NetQuakeProxy(proxy_port, srv_port, is_pext2=is_pext2, rtt_ms=rtt_ms)
        srv = None
        cli = None
        try:
            creationflags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            srv = subprocess.Popen(
                [str(exe), "-basedir", str(srv_dir), "-noquakeimport", "-dedicated", "4", "-port", str(srv_port)],
                cwd=str(srv_dir),
                creationflags=creationflags,
            )
            time.sleep(1.2)
            cli = subprocess.Popen(
                [str(exe), "-basedir", str(cli_dir), "-noquakeimport", "-nosound", "-window", "-width", "640", "-height", "480"],
                cwd=str(cli_dir),
            )

            deadline = time.perf_counter() + 12.0
            while not proxy.first_move_seen and time.perf_counter() < deadline:
                time.sleep(0.05)
            if not proxy.first_move_seen:
                raise RuntimeError(f"Client never sent clc_move for {case['name']}")

            hwnd = find_window_for_pid(cli.pid, timeout=5.0)
            if not hwnd:
                raise RuntimeError(f"Could not find client HWND for {case['name']}")

            mouse_move = bool(case.get("mouse_move", False))
            if mouse_move:
                if not focus_window_for_raw_mouse(hwnd):
                    raise RuntimeError(
                        f"{case['name']} requires an unlocked interactive foreground desktop for raw mouse SendInput"
                    )

            time.sleep(warmup)

            if mouse_move and not focus_window_for_raw_mouse(hwnd):
                raise RuntimeError(f"Lost foreground focus before measuring {case['name']}")

            cpu_start = get_process_cpu_seconds(cli.pid)
            t_start = time.perf_counter()
            proxy.start_measuring()

            tap_hold = case.get("tap_hold_sec", 0.012)
            tap_period = case.get("tap_period_sec", 0.0733)
            rel_test = bool(case.get("rel_test", False))
            mouse_btn = bool(case.get("mouse_btn", False))
            next_tap = t_start + 0.041
            t_end = t_start + duration
            flick_dir = 1

            while True:
                now = time.perf_counter()
                if now >= t_end:
                    break
                if now >= next_tap:
                    if rel_test:
                        proxy.note_rel_press(now)
                        post_key(hwnd, ord("G"), True)
                        time.sleep(0.008)
                        post_key(hwnd, ord("G"), False)
                    elif mouse_move:
                        proxy.note_tap_press(now, is_mouse_move=True)
                        send_raw_mouse_move(40 * flick_dir, 0)
                        flick_dir = -flick_dir
                    elif mouse_btn:
                        proxy.note_tap_press(now)
                        post_mouse_left(hwnd, True)
                        time.sleep(tap_hold)
                        post_mouse_left(hwnd, False)
                    else:
                        proxy.note_tap_press(now)
                        post_key(hwnd, ord("F"), True)
                        time.sleep(tap_hold)
                        post_key(hwnd, ord("F"), False)
                    next_tap += tap_period
                else:
                    sleep_s = min(0.001, next_tap - now, t_end - now)
                    if sleep_s > 0:
                        time.sleep(sleep_s)

            proxy.stop_measuring()
            t_stop = time.perf_counter()
            cpu_stop = get_process_cpu_seconds(cli.pid)
            wall = t_stop - t_start
            cpu_pct = ((cpu_stop - cpu_start) / wall) * 100.0 if wall > 0 else 0.0
            res = proxy.snapshot_results(wall, cpu_pct)
            if mouse_move and res["taps_seen_wire"] == 0:
                raise RuntimeError(
                    f"No raw mouse yaw changes observed in {case['name']} (is the desktop locked or unfocused?)"
                )
            return res
        finally:
            if cli is not None and cli.poll() is None:
                cli.terminate()
                try:
                    cli.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    cli.kill()
            if srv is not None and srv.poll() is None:
                srv.terminate()
                try:
                    srv.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    srv.kill()
            proxy.close()


def build_cases(smoke: bool, include_mouse_motion: bool) -> list[dict]:
    if smoke:
        cases = [
            dict(name="nq72_250_off",    srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="nq72_250_ll1",    srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="pext2_72_250_ll2", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=2),
            dict(name="mbtn_250_off",    srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0, mouse_btn=True),
            dict(name="mbtn_250_ll1",    srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1, mouse_btn=True),
            dict(name="rel_250_off",     srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0, rel_test=True),
            dict(name="rel_250_ll1",     srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1, rel_test=True),
        ]
    else:
        cases = [
            # 1. Server tick-rate sweep (20, 30, 60, 72 Hz) at default host_maxfps 250 (Classic NQ)
            dict(name="nq20_250_off", srv_hz=20, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="nq20_250_ll1", srv_hz=20, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="nq30_250_off", srv_hz=30, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="nq30_250_ll1", srv_hz=30, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="nq60_250_off", srv_hz=60, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="nq60_250_ll1", srv_hz=60, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="nq72_250_off", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="nq72_250_ll1", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="nq72_144_off", srv_hz=72, nopext=1, nqphys=1, maxfps=144, sys_throttle=0.02, lowlatency=0),
            dict(name="nq72_144_ll1", srv_hz=72, nopext=1, nqphys=1, maxfps=144, sys_throttle=0.02, lowlatency=1),

            # 2. Negative host_maxfps (-72) + sys_throttle comparison (72 Hz Classic NQ)
            dict(name="nq72_neg72_th002", srv_hz=72, nopext=1, nqphys=1, maxfps=-72, sys_throttle=0.02, lowlatency=0),
            dict(name="nq72_neg72_th0",   srv_hz=72, nopext=1, nqphys=1, maxfps=-72, sys_throttle=0.0,  lowlatency=0),
            dict(name="nq72_neg72_ll1",   srv_hz=72, nopext=1, nqphys=1, maxfps=-72, sys_throttle=0.02, lowlatency=1),

            # 3. Modern PEXT2 (sv_nqplayerphysics 0, 72 Hz): off vs mode 1 vs mode 2 (phase steering)
            dict(name="pext2_72_250_off", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=0),
            dict(name="pext2_72_250_ll1", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=1),
            dict(name="pext2_72_250_ll2", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=2),

            # 4. Mouse button click (MOUSE1 -> +attack) with VSync off and VSync on
            dict(name="mbtn_250_off",   srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0, mouse_btn=True),
            dict(name="mbtn_250_ll1",   srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1, mouse_btn=True),
            dict(name="mbtn_vsync_off", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0, mouse_btn=True, vsync=1),
            dict(name="mbtn_vsync_ll1", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1, mouse_btn=True, vsync=1),

            # 5. Reliable command flush (250 FPS & 144 FPS, 72 Hz)
            dict(name="rel_250_off", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=0, rel_test=True),
            dict(name="rel_250_ll1", srv_hz=72, nopext=1, nqphys=1, maxfps=250, sys_throttle=0.02, lowlatency=1, rel_test=True),
            dict(name="rel_144_ll1", srv_hz=72, nopext=1, nqphys=1, maxfps=144, sys_throttle=0.02, lowlatency=1, rel_test=True),
        ]

    if include_mouse_motion:
        cases.extend([
            dict(name="mmove_250_off", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=0, mouse_move=True),
            dict(name="mmove_250_ll1", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=1, mouse_move=True),
            dict(name="mmove_250_ll2", srv_hz=72, nopext=0, nqphys=0, maxfps=250, sys_throttle=0.02, lowlatency=2, mouse_move=True),
        ])
    return cases


def main() -> None:
    parser = argparse.ArgumentParser(description="Wire-level NetQuake latency benchmark for QSS-M")
    parser.add_argument("--exe", required=True, type=Path, help="Path to quakespasm.exe")
    parser.add_argument("--pak", required=True, type=Path, help="Path to id1/pak0.pak")
    parser.add_argument("--rtt", type=float, default=0.0, help="Simulated symmetric RTT in ms (default: 0)")
    parser.add_argument("--warmup", type=float, default=20.0, help="Warmup seconds before sampling (default: 20)")
    parser.add_argument("--duration", type=float, default=15.0, help="Measurement seconds per run (default: 15)")
    parser.add_argument("--repeats", type=int, default=2, help="Number of interleaved repeats (default: 2)")
    parser.add_argument("--smoke", action="store_true", help="Quick 7-case smoke verification")
    parser.add_argument("--mouse-motion", action="store_true", help="Include raw SendInput mouse-motion cases (requires unlocked desktop)")
    parser.add_argument("--filter", type=str, default="", help="Substring filter for case names")
    parser.add_argument("--out", type=Path, default=None, help="Optional JSON output path")
    args = parser.parse_args()

    winmm = ctypes.windll.winmm
    winmm.timeBeginPeriod(1)
    try:
        cases = build_cases(args.smoke, args.mouse_motion)
        if args.filter:
            cases = [c for c in cases if args.filter in c["name"]]
        all_runs: dict[str, list[dict]] = {c["name"]: [] for c in cases}
        port = 26400

        for rep in range(args.repeats):
            order = cases if (rep % 2 == 0) else list(reversed(cases))
            print(
                f"=== Repeat {rep + 1}/{args.repeats} (rtt={args.rtt}ms, warmup={args.warmup}s, duration={args.duration}s) ===",
                flush=True,
            )
            for c in order:
                port += 2
                res = run_case(args.exe, args.pak, c, args.warmup, args.duration, port, args.rtt)
                all_runs[c["name"]].append(res)
                k2w = res["key_to_wire_ms"]
                w2s = res["wire_to_srv_ms"]
                k2s = res["key_to_srv_ms"]
                rel = res["rel_key_to_wire_ms"]
                echo = res["snap_to_echo_ms"]
                print(
                    f"{c['name']:<18} net={res['effective_netfps']:5.1f} "
                    f"k2w={k2w['mean']:5.2f}(p95={k2w['p95']:5.2f},p99={k2w['p99']:5.2f}) "
                    f"w2s={w2s['mean']:5.2f} "
                    f"tot={k2s['mean']:5.2f}(p95={k2s['p95']:5.2f},p99={k2s['p99']:5.2f}) "
                    f"rel={rel['mean']:5.2f}(p95={rel['p95']:5.2f},p99={rel['p99']:5.2f}) "
                    f"missed={res['ticks_0']:3d}({res['missed_tick_pct']:4.1f}%) "
                    f"t0/1/2+={res['ticks_0']}/{res['ticks_1']}/{res['ticks_2plus']} "
                    f"tapS={res['tap_srv_tick_pct']:5.1f}% echo={echo['mean']:5.2f} cpu={res['cpu_pct']:4.1f}%",
                    flush=True,
                )

        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps({"args": vars(args), "runs": all_runs}, indent=2, default=str), encoding="utf-8")
            print(f"Wrote raw results to {args.out}", flush=True)
    finally:
        winmm.timeEndPeriod(1)


if __name__ == "__main__":
    main()
