#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Build a frame-accurate input table for an OBS instant replay.

The OBS plugin (obs-mouselog) writes one ``<replay>.mouselog.json`` sidecar per
saved replay.  That sidecar contains the capture timestamp (CTS) of the video
frames that were in the replay buffer, so the 1 kHz input log can be mapped to
video frames without guessing.

Usage examples
--------------
    python mouselog_align.py "D:/Videos/replay 2026-12-02 12-00-00.mp4"
    python mouselog_align.py "D:/Videos/replay.mp4" --offset-frames 1
    python mouselog_align.py "D:/Videos/obs-mouselog" --out "D:/Videos/tables"

The result is an .xlsx workbook with these sheets:
    对齐信息  metadata and alignment quality
    逐帧      one row per video frame (delta, cumulative position, buttons)
    事件      one row per input event inside the replay window
    每秒      per-second aggregates
    轨迹      cumulative X/Y chart

Only Python 3.9+ and openpyxl are required.  OpenCV is used to read the video
frame count; if it is missing, pass --frames explicitly.
"""

from __future__ import annotations

import argparse
import bisect
import json
import math
import sys
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

TOOL_VERSION = "1.0"

KIND_NAMES = {
    "m": "移动",
    "b": "按键",
    "w": "滚轮",
    "k": "键盘",
    "f": "窗口",
    "x": "标记",
}

BUTTON_NAMES = {
    1: "左键",
    2: "右键",
    3: "中键",
    4: "侧键1",
    5: "侧键2",
}

BUTTON_SHORT = {1: "L", 2: "R", 3: "M", 4: "X1", 5: "X2"}

# Set-1 scancodes. 0x100 marks the E0 prefix, 0x200 the E1 prefix.
SCANCODES = {
    0x01: "Esc",
    0x02: "1",
    0x03: "2",
    0x04: "3",
    0x05: "4",
    0x06: "5",
    0x07: "6",
    0x08: "7",
    0x09: "8",
    0x0A: "9",
    0x0B: "0",
    0x0C: "-",
    0x0D: "=",
    0x0E: "Backspace",
    0x0F: "Tab",
    0x10: "Q",
    0x11: "W",
    0x12: "E",
    0x13: "R",
    0x14: "T",
    0x15: "Y",
    0x16: "U",
    0x17: "I",
    0x18: "O",
    0x19: "P",
    0x1A: "[",
    0x1B: "]",
    0x1C: "Enter",
    0x1D: "Ctrl",
    0x1E: "A",
    0x1F: "S",
    0x20: "D",
    0x21: "F",
    0x22: "G",
    0x23: "H",
    0x24: "J",
    0x25: "K",
    0x26: "L",
    0x27: ";",
    0x28: "'",
    0x29: "`",
    0x2A: "Shift",
    0x2B: "\\",
    0x2C: "Z",
    0x2D: "X",
    0x2E: "C",
    0x2F: "V",
    0x30: "B",
    0x31: "N",
    0x32: "M",
    0x33: ",",
    0x34: ".",
    0x35: "/",
    0x36: "RShift",
    0x37: "Numpad*",
    0x38: "Alt",
    0x39: "Space",
    0x3A: "CapsLock",
    0x3B: "F1",
    0x3C: "F2",
    0x3D: "F3",
    0x3E: "F4",
    0x3F: "F5",
    0x40: "F6",
    0x41: "F7",
    0x42: "F8",
    0x43: "F9",
    0x44: "F10",
    0x45: "NumLock",
    0x46: "ScrollLock",
    0x47: "Numpad7",
    0x48: "Numpad8",
    0x49: "Numpad9",
    0x4A: "Numpad-",
    0x4B: "Numpad4",
    0x4C: "Numpad5",
    0x4D: "Numpad6",
    0x4E: "Numpad+",
    0x4F: "Numpad1",
    0x50: "Numpad2",
    0x51: "Numpad3",
    0x52: "Numpad0",
    0x53: "Numpad.",
    0x57: "F11",
    0x58: "F12",
    0x11C: "NumpadEnter",
    0x11D: "RCtrl",
    0x135: "Numpad/",
    0x138: "RAlt",
    0x147: "Home",
    0x148: "Up",
    0x149: "PgUp",
    0x14B: "Left",
    0x14D: "Right",
    0x14F: "End",
    0x150: "Down",
    0x151: "PgDn",
    0x152: "Insert",
    0x153: "Delete",
    0x15B: "LWin",
    0x15C: "RWin",
    0x15D: "Menu",
}


@dataclass
class Event:
    t_ns: int
    kind: str
    code: int
    value: int
    dx: int
    dy: int
    flags: int


@dataclass
class FrameAgg:
    dx: int = 0
    dy: int = 0
    moves: int = 0
    down: List[str] = field(default_factory=list)
    up: List[str] = field(default_factory=list)
    key_down: List[str] = field(default_factory=list)
    key_up: List[str] = field(default_factory=list)


def fail(message: str) -> "None":
    print(f"错误: {message}", file=sys.stderr)
    raise SystemExit(2)


def warn(message: str) -> None:
    print(f"提示: {message}", file=sys.stderr)


def import_cv2():
    try:
        import cv2  # type: ignore

        return cv2
    except Exception:
        pass

    candidates: List[Path] = [Path.cwd() / "work" / "pylibs"]
    here = Path(__file__).resolve()
    for parent in here.parents:
        candidates.append(parent / "work" / "pylibs")
    for candidate in candidates:
        if candidate.is_dir():
            sys.path.insert(0, str(candidate))
            try:
                import cv2  # type: ignore

                return cv2
            except Exception:
                sys.path.pop(0)
    return None


def iso_utc(unix_ns: int) -> str:
    if not unix_ns:
        return ""
    dt = datetime.fromtimestamp(unix_ns / 1e9, tz=timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%S.") + f"{(unix_ns // 1_000_000) % 1000:03d}Z"


def scancode_name(code: int) -> str:
    name = SCANCODES.get(code)
    if name:
        return name
    if code & 0x100:
        return f"E0-{code & 0xFF:02X}"
    return f"0x{code:02X}"


def resolve_sidecars(target: Path) -> List[Path]:
    if target.is_file() and target.suffix.lower() == ".json":
        return [target]
    if target.is_file():
        candidates = [Path(str(target) + ".mouselog.json"), target.with_suffix(".mouselog.json")]
        for candidate in candidates:
            if candidate.is_file():
                return [candidate]
        return []
    if target.is_dir():
        direct = sorted(target.glob("*.mouselog.json"))
        if direct:
            return direct
        found: List[Path] = []
        for sidecar in sorted(target.rglob("*.mouselog.json")):
            found.append(sidecar)
        return found
    return []


def load_sidecar(path: Path) -> Dict[str, Any]:
    with path.open("r", encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        fail(f"{path} 不是有效的对齐文件")
    return data


def resolve_events_file(sidecar: Dict[str, Any], sidecar_path: Path) -> Optional[Path]:
    raw = sidecar.get("events_file") or ""
    if raw:
        path = Path(raw)
        if path.is_file():
            return path
    session = sidecar.get("session_dir") or ""
    if session:
        path = Path(session) / "events.csv"
        if path.is_file():
            return path
    sibling = sidecar_path.parent / "events.csv"
    if sibling.is_file():
        return sibling
    return None


def probe_video(video_path: Path, fps_override: Optional[float], frames_override: Optional[int]):
    fps = fps_override
    frames = frames_override
    width = height = 0

    if fps is None or frames is None:
        cv2 = import_cv2()
        if cv2 is None:
            fail("读取视频需要 OpenCV（cv2）；可先 pip install opencv-python，或用 --fps/--frames 手动指定。")
        capture = cv2.VideoCapture(str(video_path))
        if not capture.isOpened():
            fail(f"无法打开视频: {video_path}")
        if fps is None:
            fps = float(capture.get(cv2.CAP_PROP_FPS))
        if frames is None:
            frames = int(round(capture.get(cv2.CAP_PROP_FRAME_COUNT)))
        width = int(capture.get(cv2.CAP_PROP_FRAME_WIDTH))
        height = int(capture.get(cv2.CAP_PROP_FRAME_HEIGHT))
        capture.release()

    if not fps or fps <= 0:
        fail("无法从视频读取 FPS，请用 --fps 指定")
    if not frames or frames <= 0:
        fail("无法从视频读取帧数，请用 --frames 指定")

    return float(fps), int(frames), width, height


def build_frame_times(sidecar: Dict[str, Any], frames: int, fps: float, offset_ns: int) -> Tuple[List[int], str]:
    fps_num = float(sidecar.get("fps_num") or 0)
    fps_den = float(sidecar.get("fps_den") or 0)
    sidecar_fps = (fps_num / fps_den) if (fps_num > 0 and fps_den > 0) else 0.0
    if sidecar_fps > 0 and abs(sidecar_fps - fps) > 1.0:
        warn(f"视频 {fps:.3f} fps 与插件记录的 {sidecar_fps:.3f} fps 不一致，按视频帧率计算")

    interval_ns = int(round(1_000_000_000.0 / fps))
    packets = sidecar.get("video_packets") or []
    cts_values: List[int] = []
    for packet in packets:
        cts = int(packet.get("cts") or 0)
        if cts > 0:
            cts_values.append(cts)

    if len(cts_values) >= frames:
        times = cts_values[-frames:]
        method = "编码包 CTS 逐帧对齐"
    elif cts_values:
        last = cts_values[-1]
        times = [last - (frames - 1 - i) * interval_ns for i in range(frames)]
        times[-len(cts_values):] = cts_values
        method = "CTS 尾部 + 帧间隔外推"
    elif sidecar.get("last_frame_cts_ns"):
        last = int(sidecar["last_frame_cts_ns"])
        times = [last - (frames - 1 - i) * interval_ns for i in range(frames)]
        method = "最后一帧 CTS + 帧间隔外推"
    else:
        anchor = int(sidecar.get("save_video_time_ns") or 0)
        if anchor <= 0:
            fail("对齐文件里没有可用的时间锚点")
        times = [anchor - (frames - 1 - i) * interval_ns for i in range(frames)]
        method = "保存时刻 + 帧间隔外推（精度约 ±2 帧）"

    if offset_ns:
        times = [t - offset_ns for t in times]

    for i in range(1, len(times)):
        if times[i] <= times[i - 1]:
            times[i] = times[i - 1] + 1
    return times, method


def read_events(path: Path, start_ns: int, end_ns: int, margin_ns: int) -> List[Event]:
    events: List[Event] = []
    with path.open("r", encoding="utf-8", errors="replace", buffering=1 << 20) as handle:
        for line in handle:
            if not line or line[0] in "#\r\n":
                continue
            parts = line.rstrip("\r\n").split(",")
            if len(parts) < 7:
                continue
            try:
                t_ns = int(parts[0])
            except ValueError:
                continue
            if t_ns < start_ns - margin_ns:
                continue
            if t_ns > end_ns + margin_ns:
                continue
            events.append(
                Event(
                    t_ns=t_ns,
                    kind=parts[1],
                    code=int(parts[2]),
                    value=int(parts[3]),
                    dx=int(parts[4]),
                    dy=int(parts[5]),
                    flags=int(parts[6]),
                )
            )
    return events


def event_label(event: Event) -> str:
    if event.kind == "b":
        return BUTTON_NAMES.get(event.code, f"按键{event.code}")
    if event.kind == "k":
        return scancode_name(event.code)
    if event.kind == "w":
        return "滚轮" if event.code == 1 else "横向滚轮"
    if event.kind == "f":
        return "进入游戏" if event.value else "离开游戏"
    if event.kind == "x":
        return f"标记 {event.code}"
    if event.kind == "m":
        return "移动"
    return event.kind


def build_tables(
    events: Sequence[Event], times: Sequence[int], interval_ns: int
) -> Tuple[List[FrameAgg], List[Tuple[int, Event]], int]:
    frames = len(times)
    aggregates = [FrameAgg() for _ in range(frames)]
    assigned: List[Tuple[int, Event]] = []

    pressed: Dict[int, str] = {}
    keys_pressed: Dict[int, str] = {}

    cursor = 0
    for event in events:
        while cursor + 1 < frames and times[cursor + 1] <= event.t_ns:
            cursor += 1
        if event.t_ns < times[0]:
            frame_index = 0
        elif event.t_ns > times[-1]:
            frame_index = frames - 1
        else:
            frame_index = cursor
        assigned.append((frame_index, event))

        aggregate = aggregates[frame_index]
        if event.kind == "m":
            aggregate.dx += event.dx
            aggregate.dy += event.dy
            aggregate.moves += 1
        elif event.kind == "b":
            name = BUTTON_SHORT.get(event.code, str(event.code))
            if event.value:
                if event.code not in pressed:
                    aggregate.down.append(name)
                pressed[event.code] = name
            else:
                pressed.pop(event.code, None)
                aggregate.up.append(name)
        elif event.kind == "k":
            name = scancode_name(event.code)
            if event.value:
                if event.code not in keys_pressed:
                    aggregate.key_down.append(name)
                keys_pressed[event.code] = name
            else:
                keys_pressed.pop(event.code, None)
                aggregate.key_up.append(name)

    return aggregates, assigned, cursor


def write_xlsx(
    out_path: Path,
    sidecar: Dict[str, Any],
    sidecar_path: Path,
    video_path: Optional[Path],
    fps: float,
    times: Sequence[int],
    aggregates: Sequence[FrameAgg],
    assigned: Sequence[Tuple[int, Event]],
    method: str,
    offset_frames: float,
    resolution: Tuple[int, int],
) -> None:
    try:
        from openpyxl import Workbook
        from openpyxl.chart import LineChart, Reference
        from openpyxl.styles import Alignment, Font, PatternFill
        from openpyxl.utils import get_column_letter
    except Exception:
        fail("生成 xlsx 需要 openpyxl：pip install openpyxl")

    frames = len(times)
    interval_ns = int(round(1_000_000_000.0 / fps))
    header_fill = PatternFill("solid", fgColor="1F4E78")
    header_font = Font(color="FFFFFF", bold=True)
    center = Alignment(horizontal="center", vertical="center")

    wb = Workbook()

    # ---------------------------------------------------------------- info
    info = wb.active
    info.title = "对齐信息"

    save_qpc = int(sidecar.get("save_qpc_ns") or 0)
    last_cts = int(sidecar.get("last_frame_cts_ns") or 0)
    save_wall = int(sidecar.get("save_wall_unix_ns") or sidecar.get("created_unix_ns") or 0)
    start_unix_anchor = int(sidecar.get("created_unix_ns") or 0)

    rows: List[Tuple[str, Any]] = [
        ("工具版本", f"mouselog_align {TOOL_VERSION}"),
        ("生成时间", iso_utc(int(datetime.now(tz=timezone.utc).timestamp() * 1e9))),
        ("回放文件", str(video_path or sidecar.get("replay") or "")),
        ("对齐文件", str(sidecar_path)),
        ("会话目录", str(sidecar.get("session_dir") or "")),
        ("事件文件", str(sidecar.get("events_file") or "")),
        ("OBS 版本", str(sidecar.get("obs_version") or "")),
        ("视频分辨率", f"{resolution[0]}x{resolution[1]}" if resolution[0] else ""),
        ("视频帧数", frames),
        ("视频帧率", round(fps, 6)),
        ("对齐方式", method),
        ("手动偏移", f"{offset_frames:+.3f} 帧"),
        ("对齐窗口起点 (UTC)", iso_utc(times[0]) if times else ""),
        ("对齐窗口终点 (UTC)", iso_utc(times[-1]) if times else ""),
        ("回放保存时刻 (UTC)", iso_utc(save_wall)),
        ("事件条数（窗口内）", len(assigned)),
        ("缓冲时长设置 (s)", sidecar.get("max_time_sec", "")),
        ("最后帧 CTS", last_cts),
        ("保存信号时刻 QPC", save_qpc),
        ("保存信号 - 最后帧 CTS (ms)", round((save_qpc - last_cts) / 1e6, 3) if (save_qpc and last_cts) else ""),
        ("帧间隔 (ns)", interval_ns),
        ("对齐不确定度", "±0.5 帧（逐帧 CTS）" if "CTS" in method and "外推" not in method else "±1~2 帧（外推）"),
    ]
    if start_unix_anchor and save_wall:
        rows.append(("录制会话开始 (UTC)", iso_utc(start_unix_anchor)))

    for column, title in ((1, "项目"), (2, "值")):
        cell = info.cell(row=1, column=column, value=title)
        cell.fill = header_fill
        cell.font = header_font
    for index, (key, value) in enumerate(rows, start=2):
        info.cell(row=index, column=1, value=key).font = Font(bold=True)
        info.cell(row=index, column=2, value=value)
    info.column_dimensions["A"].width = 30
    info.column_dimensions["B"].width = 80

    # --------------------------------------------------------------- frame
    frames_ws = wb.create_sheet("逐帧")
    headers = [
        "帧号",
        "视频时间(s)",
        "距保存(s)",
        "ΔX",
        "ΔY",
        "累计X",
        "累计Y",
        "按键状态",
        "本帧按下",
        "本帧松开",
        "键盘按下",
        "键盘松开",
    ]
    for column, title in enumerate(headers, start=1):
        cell = frames_ws.cell(row=1, column=column, value=title)
        cell.fill = header_fill
        cell.font = header_font
        cell.alignment = center

    start_ns = times[0]
    last_ns = times[-1]
    cum_x = 0
    cum_y = 0
    pressed_names: List[str] = []
    pressed_set: set = set()

    # Replay the button state so each row shows the state at the end of the frame.
    frame_buttons: List[str] = []
    state: Dict[int, str] = {}
    for aggregate in aggregates:
        for name in aggregate.down:
            state[name] = name
        for name in aggregate.up:
            state.pop(name, None)
        frame_buttons.append(" ".join(sorted(state.keys())))

    for index, aggregate in enumerate(aggregates):
        cum_x += aggregate.dx
        cum_y += aggregate.dy
        row = index + 2
        frames_ws.cell(row=row, column=1, value=index)
        frames_ws.cell(row=row, column=2, value=(times[index] - start_ns) / 1e9).number_format = "0.000"
        frames_ws.cell(row=row, column=3, value=(times[index] - last_ns) / 1e9).number_format = "0.000"
        frames_ws.cell(row=row, column=4, value=aggregate.dx)
        frames_ws.cell(row=row, column=5, value=aggregate.dy)
        frames_ws.cell(row=row, column=6, value=cum_x)
        frames_ws.cell(row=row, column=7, value=cum_y)
        frames_ws.cell(row=row, column=8, value=frame_buttons[index])
        frames_ws.cell(row=row, column=9, value=" ".join(aggregate.down))
        frames_ws.cell(row=row, column=10, value=" ".join(aggregate.up))
        frames_ws.cell(row=row, column=11, value=" ".join(aggregate.key_down))
        frames_ws.cell(row=row, column=12, value=" ".join(aggregate.key_up))

    frames_ws.freeze_panes = "A2"
    frames_ws.auto_filter.ref = f"A1:L{frames + 1}"
    widths = [8, 13, 12, 9, 9, 10, 10, 20, 14, 14, 14, 14]
    for column, width in enumerate(widths, start=1):
        frames_ws.column_dimensions[get_column_letter(column)].width = width

    # -------------------------------------------------------------- events
    events_ws = wb.create_sheet("事件")
    event_headers = ["帧号", "视频时间(s)", "原始时间(ns)", "类型", "对象", "值", "ΔX", "ΔY", "帧内偏移(ms)"]
    for column, title in enumerate(event_headers, start=1):
        cell = events_ws.cell(row=1, column=column, value=title)
        cell.fill = header_fill
        cell.font = header_font
        cell.alignment = center

    for row, (frame_index, event) in enumerate(assigned, start=2):
        events_ws.cell(row=row, column=1, value=frame_index)
        events_ws.cell(row=row, column=2, value=(times[frame_index] - start_ns) / 1e9).number_format = "0.000"
        events_ws.cell(row=row, column=3, value=event.t_ns)
        events_ws.cell(row=row, column=4, value=KIND_NAMES.get(event.kind, event.kind))
        events_ws.cell(row=row, column=5, value=event_label(event))
        events_ws.cell(row=row, column=6, value=event.value)
        events_ws.cell(row=row, column=7, value=event.dx)
        events_ws.cell(row=row, column=8, value=event.dy)
        events_ws.cell(
            row=row,
            column=9,
            value=round((event.t_ns - times[frame_index]) / 1e6, 3) if event.kind != "m" else "",
        )

    events_ws.freeze_panes = "A2"
    if assigned:
        events_ws.auto_filter.ref = f"A1:I{len(assigned) + 1}"
    for column, width in enumerate([8, 13, 20, 10, 14, 8, 8, 8, 14], start=1):
        events_ws.column_dimensions[get_column_letter(column)].width = width

    # ------------------------------------------------------------- seconds
    seconds_ws = wb.create_sheet("每秒")
    second_headers = ["秒", "事件数", "移动事件", "ΔX", "ΔY", "距离(计数)", "左键", "右键", "键盘"]
    for column, title in enumerate(second_headers, start=1):
        cell = seconds_ws.cell(row=1, column=column, value=title)
        cell.fill = header_fill
        cell.font = header_font
        cell.alignment = center

    buckets: Dict[int, Dict[str, float]] = {}
    for frame_index, event in assigned:
        second = int((event.t_ns - start_ns) / 1e9)
        bucket = buckets.setdefault(
            second, {"events": 0, "moves": 0, "dx": 0, "dy": 0, "dist": 0.0, "lmb": 0, "rmb": 0, "keys": 0}
        )
        bucket["events"] += 1
        if event.kind == "m":
            bucket["moves"] += 1
            bucket["dx"] += event.dx
            bucket["dy"] += event.dy
            bucket["dist"] += math.hypot(event.dx, event.dy)
        elif event.kind == "b" and event.value:
            if event.code == 1:
                bucket["lmb"] += 1
            elif event.code == 2:
                bucket["rmb"] += 1
        elif event.kind == "k":
            bucket["keys"] += 1

    for row, second in enumerate(sorted(buckets), start=2):
        bucket = buckets[second]
        seconds_ws.cell(row=row, column=1, value=second)
        seconds_ws.cell(row=row, column=2, value=bucket["events"])
        seconds_ws.cell(row=row, column=3, value=bucket["moves"])
        seconds_ws.cell(row=row, column=4, value=bucket["dx"])
        seconds_ws.cell(row=row, column=5, value=bucket["dy"])
        seconds_ws.cell(row=row, column=6, value=round(bucket["dist"], 2))
        seconds_ws.cell(row=row, column=7, value=bucket["lmb"])
        seconds_ws.cell(row=row, column=8, value=bucket["rmb"])
        seconds_ws.cell(row=row, column=9, value=bucket["keys"])

    for column, width in enumerate([8, 12, 12, 10, 10, 14, 8, 8, 8], start=1):
        seconds_ws.column_dimensions[get_column_letter(column)].width = width

    # --------------------------------------------------------------- chart
    chart_ws = wb.create_sheet("轨迹")
    chart = LineChart()
    chart.title = "鼠标累计位移（计数）"
    chart.y_axis.title = "计数"
    chart.x_axis.title = "帧"
    chart.height = 10
    chart.width = 24
    data = Reference(frames_ws, min_col=6, max_col=7, min_row=1, max_row=frames + 1)
    categories = Reference(frames_ws, min_col=1, min_row=2, max_row=frames + 1)
    chart.add_data(data, titles_from_data=True)
    chart.set_categories(categories)
    chart_ws.add_chart(chart, "B2")

    wb.save(out_path)


def process_sidecar(sidecar_path: Path, args: argparse.Namespace) -> Optional[Path]:
    sidecar = load_sidecar(sidecar_path)

    replay_value = sidecar.get("replay") or ""
    video_path: Optional[Path] = Path(replay_value) if replay_value else None
    if video_path is not None and not video_path.is_file():
        warn(f"对齐文件记录的视频不存在: {video_path}")
        fallback = sidecar_path.with_name(sidecar_path.name.replace(".mouselog.json", ""))
        if fallback.is_file():
            video_path = fallback
        else:
            video_path = None

    if video_path is None and not args.frames:
        fail(f"找不到视频，且没有 --frames: {sidecar_path}")

    if video_path is not None:
        fps, frames, width, height = probe_video(video_path, args.fps, args.frames)
    else:
        fps = float(args.fps or (sidecar.get("fps_num", 60) / max(1, sidecar.get("fps_den", 1))))
        frames = int(args.frames)
        width = height = 0

    offset_ns = int(round(args.offset_frames * 1_000_000_000.0 / fps)) + int(round(args.offset_ms * 1e6))
    times, method = build_frame_times(sidecar, frames, fps, offset_ns)

    interval_ns = int(round(1_000_000_000.0 / fps))

    events_file = resolve_events_file(sidecar, sidecar_path)
    if events_file is None:
        fail(f"找不到事件 CSV（events.csv）: {sidecar_path}")

    events = read_events(events_file, times[0], times[-1], max(1, interval_ns // 2))
    events.sort(key=lambda event: event.t_ns)
    if not events:
        warn("对齐窗口内没有事件；表格将只有帧数据")

    aggregates, assigned, _ = build_tables(events, times, interval_ns)

    out_dir = Path(args.out) if args.out else (video_path.parent if video_path else sidecar_path.parent)
    out_dir.mkdir(parents=True, exist_ok=True)
    stem = video_path.stem if video_path else sidecar_path.name.replace(".mouselog.json", "")
    out_path = out_dir / f"{stem}.mouselog.xlsx"

    write_xlsx(
        out_path,
        sidecar,
        sidecar_path,
        video_path,
        fps,
        times,
        aggregates,
        assigned,
        method,
        args.offset_frames + args.offset_ms * fps / 1000.0,
        (width, height),
    )

    duration = (times[-1] - times[0]) / 1e9 if len(times) > 1 else 0.0
    print(f"[OK] {out_path}")
    print(f"  视频 {frames} 帧 @ {fps:.3f} fps，窗口 {duration:.2f}s，事件 {len(assigned)} 条")
    print(f"  对齐方式: {method}")
    save_qpc = int(sidecar.get("save_qpc_ns") or 0)
    last_cts = int(sidecar.get("last_frame_cts_ns") or 0)
    if save_qpc and last_cts:
        print(f"  保存信号 - 最后帧 CTS: {(save_qpc - last_cts) / 1e6:.2f} ms")
    return out_path


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="把 obs-mouselog 的 1kHz 输入日志对齐到即时回放视频帧，生成 xlsx 表格。",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument("target", help="回放视频、.mouselog.json 或包含它们的目录")
    parser.add_argument("--out", help="输出目录（默认与视频同目录）")
    parser.add_argument("--offset-frames", type=float, default=0.0, help="手动微调（帧）：正数表示把输入事件整体后移")
    parser.add_argument("--offset-ms", type=float, default=0.0, help="手动微调（毫秒），与 --offset-frames 叠加")
    parser.add_argument("--fps", type=float, default=None, help="覆盖视频帧率")
    parser.add_argument("--frames", type=int, default=None, help="覆盖视频帧数")
    args = parser.parse_args(argv)

    target = Path(args.target)
    if not target.exists():
        fail(f"路径不存在: {target}")

    sidecars = resolve_sidecars(target)
    if not sidecars:
        fail("没有找到 .mouselog.json。请确认插件已记录，并且回放保存在记录期间。")

    if len(sidecars) > 1:
        print(f"找到 {len(sidecars)} 个对齐文件，逐个处理")

    produced = 0
    for sidecar_path in sidecars:
        try:
            if process_sidecar(sidecar_path, args) is not None:
                produced += 1
        except SystemExit:
            raise
        except Exception as error:  # noqa: BLE001
            warn(f"处理 {sidecar_path.name} 失败: {error}")

    if produced == 0:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
