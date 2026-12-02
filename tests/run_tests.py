"""End-to-end test for tools/mouselog_align.py.

Builds a synthetic replay (60 fps, 180 frames), a 1 kHz input log and a
sidecar with per-frame CTS timestamps, then checks the generated workbook.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
ROOT = REPO.parent
sys.path.insert(0, str(ROOT / "work" / "pylibs"))
ALIGNER = REPO / "tools" / "mouselog_align.py"
TMP = HERE / "_tmp"

FPS = 60
FRAMES = 180
T0 = 1_700_000_000_000_000_000


def build_fixture():
    import cv2
    import numpy as np

    TMP.mkdir(parents=True, exist_ok=True)
    video = TMP / "replay.avi"
    writer = cv2.VideoWriter(str(video), cv2.VideoWriter_fourcc(*"MJPG"), float(FPS), (320, 240))
    if not writer.isOpened():
        raise RuntimeError("cv2 VideoWriter could not be opened")
    for index in range(FRAMES):
        frame = np.full((240, 320, 3), 25, dtype=np.uint8)
        cv2.putText(frame, str(index), (10, 130), cv2.FONT_HERSHEY_SIMPLEX, 2.0, (255, 255, 255), 3)
        writer.write(frame)
    writer.release()

    session = TMP / "session"
    session.mkdir(exist_ok=True)
    events = session / "events.csv"

    lines = [
        "# obs-mouselog v1",
        f"# session={session}",
        f"# start_unix_ns={T0}",
        f"# start_qpc_ns={T0}",
        "# obs_version=31.1.1",
        f"# fps={FPS}/1",
        "t_ns,kind,code,value,dx,dy,flags",
    ]

    def add(t_ns, kind, code=0, value=0, dx=0, dy=0, flags=0):
        lines.append(f"{t_ns},{kind},{code},{value},{dx},{dy},{flags}")

    add(T0 - 500_000_000, "m", dx=99, dy=99)  # outside, must be dropped
    add(T0, "f", value=1)
    for ms in range(0, 3000):
        add(T0 + ms * 1_000_000, "m", dx=(ms % 7) - 3, dy=(ms % 5) - 2)
    add(T0 + 800_000_000, "k", code=0x11, value=1)  # W down
    add(T0 + 900_000_000, "k", code=0x11, value=0)  # W up
    add(T0 + 1_000_000_000, "b", code=1, value=1)  # left down
    add(T0 + 1_200_000_000, "b", code=1, value=0)  # left up
    add(T0 + 3_500_000_000, "m", dx=55, dy=55)  # outside, must be dropped

    events.write_text("\n".join(lines) + "\n", encoding="utf-8")

    interval = int(round(1_000_000_000 / FPS))
    packets = [{"pts": index * 1001, "cts": T0 + int(round(index * 1_000_000_000 / FPS))} for index in range(FRAMES)]
    sidecar = {
        "version": 1,
        "replay": str(video),
        "events_file": str(events),
        "session_dir": str(session),
        "created_unix_ns": T0,
        "save_qpc_ns": packets[-1]["cts"] + 35_000_000,
        "save_video_time_ns": packets[-1]["cts"] + 40_000_000,
        "save_wall_unix_ns": T0 + 3_000_000_000,
        "last_frame_cts_ns": packets[-1]["cts"],
        "fps_num": FPS,
        "fps_den": 1,
        "frame_interval_ns": interval,
        "max_time_sec": 20,
        "obs_version": "31.1.1",
        "video_packets": packets,
    }
    (TMP / "replay.avi.mouselog.json").write_text(json.dumps(sidecar), encoding="utf-8")
    return video, sidecar, interval


def run_aligner(target: Path, out_dir: Path, extra=None):
    command = [sys.executable, str(ALIGNER), str(target), "--out", str(out_dir)]
    if extra:
        command.extend(extra)
    environment = dict(os.environ)
    environment["PYTHONIOENCODING"] = "utf-8"
    result = subprocess.run(
        command, capture_output=True, text=True, encoding="utf-8", errors="replace", env=environment
    )
    print(result.stdout)
    if result.returncode != 0:
        print(result.stderr, file=sys.stderr)
        raise SystemExit(f"aligner failed with {result.returncode}")
    return result


def check_workbook(path: Path, interval: int):
    from openpyxl import load_workbook

    workbook = load_workbook(path)
    assert set(["对齐信息", "逐帧", "事件", "每秒", "轨迹"]).issubset(set(workbook.sheetnames)), workbook.sheetnames

    frames_ws = workbook["逐帧"]
    assert frames_ws.max_row == FRAMES + 1, frames_ws.max_row

    # Frame 60 starts exactly at T0 + 1.0 s and ends before frame 61.
    row = 60 + 2
    assert frames_ws.cell(row=row, column=1).value == 60
    assert frames_ws.cell(row=row, column=8).value == "L", frames_ws.cell(row=row, column=8).value
    assert "L" in (frames_ws.cell(row=row, column=9).value or "")

    frame_start = T0 + round(60 * 1_000_000_000 / FPS)
    frame_end = T0 + round(61 * 1_000_000_000 / FPS)
    in_frame = [ms for ms in range(3000) if frame_start <= T0 + ms * 1_000_000 < frame_end]
    assert len(in_frame) == 17, len(in_frame)
    expected_dx = sum((ms % 7) - 3 for ms in in_frame)
    assert frames_ws.cell(row=row, column=4).value == expected_dx, (
        frames_ws.cell(row=row, column=4).value,
        expected_dx,
    )

    # Cumulative X covers every frame up to and including frame 60.
    expected_cum = sum((ms % 7) - 3 for ms in range(3000) if T0 + ms * 1_000_000 < frame_end)
    assert frames_ws.cell(row=row, column=6).value == expected_cum, (
        frames_ws.cell(row=row, column=6).value,
        expected_cum,
    )

    events_ws = workbook["事件"]
    button_rows = [
        row
        for row in events_ws.iter_rows(min_row=2, values_only=True)
        if row[3] == "按键" and row[4] == "左键" and row[5] == 1
    ]
    assert len(button_rows) == 1, button_rows
    assert button_rows[0][0] == 60, button_rows[0]

    # Keyboard W down at 0.8 s -> frame 48.
    key_rows = [row for row in events_ws.iter_rows(min_row=2, values_only=True) if row[3] == "键盘" and row[5] == 1]
    assert len(key_rows) == 1 and key_rows[0][0] == 48, key_rows

    info = {row[0]: row[1] for row in workbook["对齐信息"].iter_rows(min_row=2, values_only=True)}
    assert info["视频帧数"] == FRAMES
    assert info["对齐方式"] == "编码包 CTS 逐帧对齐", info["对齐方式"]
    assert abs(info["保存信号 - 最后帧 CTS (ms)"] - 35.0) < 0.01

    seconds_ws = workbook["每秒"]
    assert seconds_ws.max_row >= 2


def main():
    video, sidecar, interval = build_fixture()
    out = TMP / "out"
    out.mkdir(exist_ok=True)

    run_aligner(video, out)
    check_workbook(out / "replay.mouselog.xlsx", interval)

    # Manual shift by one frame must move the button to frame 61.
    shifted = TMP / "out_shift"
    shifted.mkdir(exist_ok=True)
    run_aligner(video, shifted, ["--offset-frames", "1"])
    from openpyxl import load_workbook

    workbook = load_workbook(shifted / "replay.mouselog.xlsx")
    events_ws = workbook["事件"]
    button = [row for row in events_ws.iter_rows(min_row=2, values_only=True) if row[3] == "按键" and row[5] == 1][0]
    assert button[0] == 61, button

    # Fallback path: no packet timestamps, use save_video_time_ns.
    fallback_dir = TMP / "fallback"
    fallback_dir.mkdir(exist_ok=True)
    fallback_sidecar = json.loads((TMP / "replay.avi.mouselog.json").read_text(encoding="utf-8"))
    fallback_sidecar["video_packets"] = []
    fallback_sidecar["last_frame_cts_ns"] = 0
    fallback_path = fallback_dir / "replay.avi.mouselog.json"
    fallback_path.write_text(json.dumps(fallback_sidecar), encoding="utf-8")
    run_aligner(fallback_path, fallback_dir / "out")
    assert (fallback_dir / "out" / "replay.mouselog.xlsx").is_file()

    # No video on disk: --frames/--fps must be enough.
    novideo_dir = TMP / "novideo"
    novideo_dir.mkdir(exist_ok=True)
    novideo_sidecar = json.loads(json.dumps(sidecar))
    novideo_sidecar["replay"] = str(novideo_dir / "missing.mp4")
    novideo_path = novideo_dir / "missing.mp4.mouselog.json"
    novideo_path.write_text(json.dumps(novideo_sidecar), encoding="utf-8")
    run_aligner(novideo_path, novideo_dir / "out", ["--frames", str(FRAMES), "--fps", str(FPS)])
    assert (novideo_dir / "out" / "missing.mp4.mouselog.xlsx").is_file()

    print("ALL TESTS PASSED")


if __name__ == "__main__":
    main()
