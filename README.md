# obs-mouselog

OBS Studio 插件（Windows）：以鼠标自身回报率记录原始鼠标移动 / 左右键 / 滚轮 / 键盘，并把这份 1 kHz 级别的输入日志**逐帧对齐**到 OBS 的即时回放（Replay Buffer）视频，最后生成 Excel 表格。

面向的场景：KovaaK's / 1w6ts 这类练枪项目，需要知道「准星在哪一帧、鼠标实际移动了多少 count、什么时候按下左键」，并与录像里的枪口火光、目标刷新逐帧对照。

---

## 1. 它记录什么

| 类型 | 内容 |
|---|---|
| 鼠标移动 | 每个 HID 报告一行：`dx` / `dy`（count），1000 Hz 鼠标约 1000 行/秒 |
| 鼠标按键 | 左 / 右 / 中 / 侧键 1 / 侧键 2，按下与抬起 |
| 滚轮 | 垂直 / 水平，带滚动量 |
| 键盘 | 扫描码 + 按下/抬起（WASD、空格、Shift 等） |
| 焦点 | 进入 / 离开目标游戏前台（用于切出窗口时停止记录） |
| 标记 | 热键插入的人工标记，便于校准 |

默认**只在目标游戏前台时写入**，所以日志里不含你在 OBS、浏览器里的移动；按进程名过滤（默认 `KovaaK's-Win64-Shipping.exe`，可在面板里改）。

数据只写本地，不联网。

---

## 2. 为什么能和回放逐帧对齐

OBS 的即时回放输出（`replay_buffer`）每个视频包都带一份 `encoder_packet_time`，其中 `cts` 是这一帧**被渲染/捕获的时刻**（`os_gettime_ns()`，与鼠标事件的时钟同源）。插件在回放输出上挂两个钩子：

1. `obs_output_add_packet_callback`：按顺序记下每个视频包的 `(pts, cts)`；
2. 输出信号 `saving`：在回放缓冲区真正开始落盘的那一瞬间，把最后 N 个视频包快照进 sidecar。

保存完成后（`OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED`），插件用 `obs_frontend_get_last_replay()` 拿到文件路径，在视频旁边写一个 `<视频>.mouselog.json`，里面就是「视频帧 ↔ 捕获时刻」的对照表。

分析脚本再用 OpenCV 读出视频的真实帧数 `N`，取 sidecar 里最后 `N` 个视频包的 `cts`，于是**每一帧都有了绝对时间**，每个输入事件用二分查找落到对应帧。精度是 ±0.5 帧（也就是 60 fps 下 ±8 ms，只受视频帧率本身限制），不再依赖「保存时刻减去时长」这种粗略估计。

如果某个编码器没给出 `cts`，会退化到「保存时刻 + 帧间隔外推」，精度约 ±2 帧，表格的「对齐信息」页会写明用了哪一种。

---

## 3. 目录

```
obs-mouselog/
  CMakeLists.txt              插件构建入口
  CMakePresets.json           windows-x64 / windows-ci-x64
  buildspec.json              插件元数据 + OBS 31.1.1 / obs-deps / Qt6 版本与哈希
  cmake/                      从 obs-plugintemplate 复制的构建脚本（GPL-2.0）
  src/
    plugin-main.cpp           模块入口、前端事件、热键、面板
    input-capture.*           Raw Input（WM_INPUT）线程，1 kHz 采集
    event-log.*               CSV 落盘、会话目录、saves.jsonl
    replay-watch.*            回放输出钩子、sidecar 生成
    dock.*                    Qt 面板
    settings.* / util.*       配置与 Windows 辅助
  data/locale/                en-US / zh-CN
  tools/mouselog_align.py     对齐 + 生成 xlsx
  tests/                      合成数据端到端测试
  .github/workflows/           GitHub Actions 自动编译
```

---

## 4. 编译（推荐：GitHub Actions，本机不需要 VS）

1. 在 GitHub 新建一个仓库（Private 也可以）。
2. 把本目录 `obs-mouselog/` 里的**全部文件**上传到仓库根目录（网页版 “Add file → Upload files” 支持整目录拖拽）。注意保留 `.github/workflows/build-windows.yml`；如果网页上传漏掉了 `.github` 目录，用 GitHub Desktop 或 `git push` 补上，否则 Actions 不会自动触发（也可以在 Actions 页手动 Run workflow）。

> **没装 Git 的最快做法**：新建仓库时不要勾选 README / .gitignore / license（保持空仓库），点仓库页的 “uploading an existing file”，在资源管理器里打开 `obs-mouselog` 文件夹，`Ctrl+A` 选中里面的**全部内容**（不是选中 `obs-mouselog` 文件夹本身），拖进网页，等 38 个文件列出来后 Commit。上传完检查仓库根目录是否出现 `.github/workflows/build-windows.yml`；若没有，用 “Add file → Create new file”，文件名直接输入 `.github/workflows/build-windows.yml`，把本地同名文件的内容粘进去再 Commit。
3. 打开 Actions 页，等 `Build Windows` 跑完（首次约 15–25 分钟：会下载 OBS 31.1.1 源码、obs-deps、Qt6，并编译 `obs-frontend-api`）。
4. 在构建记录底部下载 `obs-mouselog-windows-x64.zip`（Actions 的 artifact 本身就是这个 zip），解压后就是 OBS 根目录该有的结构：

```
obs-plugins/64bit/obs-mouselog.dll
data/obs-plugins/obs-mouselog/locale/{en-US,zh-CN}.ini
README.md
```

> 本机没有装 Visual Studio/CMake 也能走这条路；CI 负责全部编译。
> 如果你有 VS 2022 + CMake 3.28+，也可以本地跑 `cmake --preset windows-ci-x64`，然后 `cmake --build --preset windows-x64 --config RelWithDebInfo`。

---

## 5. 安装

把 zip 里的两个顶层目录合并进 OBS 安装目录（通常是 `C:\Program Files\obs-studio\`）：

```
obs-plugins\64bit\obs-mouselog.dll
data\obs-plugins\obs-mouselog\locale\*.ini
```

便携版 OBS 就放到便携版根目录。重启 OBS，在「停靠窗口 → 鼠标记录 1 kHz」里能看到面板。

也可以直接用仓库里的脚本（自动备份旧 DLL、检查 OBS 目录、拒绝在 OBS 运行时安装）：

```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1 -Package .\obs-mouselog-windows-x64.zip -ObsRoot "F:\obs\obs-studio"
# 卸载
powershell -ExecutionPolicy Bypass -File .\install.ps1 -ObsRoot "F:\obs\obs-studio" -Uninstall
```

> 本仓库的 CI 以 OBS 31.1.1 为基线编译。已对照 OBS 33.0.3 检查：插件用到的 `obs.dll` / `obs-frontend-api.dll` 导出全部存在，`obs_frontend_event` 中我们用到的枚举值也没有变化；OBS 33 自带 Qt 6.11，Qt6 保证同大版本二进制兼容，所以 31.1.1 编出来的插件应在 33.x 上正常加载。若你的 OBS 更老（< 31.1），会缺少 `obs_output_add_packet_callback`。

要求 **OBS 31.1 或更新**（插件用到了 31.x 的回放包回调 API）。

---

## 6. 使用

1. OBS 设置 → 输出 → 打开「回放缓冲区」（建议 20 s 以上，够一局 1w6ts 的一段）。
2. 面板里点「开始记录」（或按热键，默认未绑定，去 设置 → 热键 里给“开始/停止鼠标记录”绑一个键）。
3. 正常练枪；每次触发「保存回放」后，视频旁边会出现 `<视频名>.mouselog.json`。
4. 停止记录，得到：

```
Videos/obs-mouselog/2026-12-02_12-34-56/
  events.csv        逐事件日志（1 kHz）
  session.json      会话元数据
  saves.jsonl       每次回放的保存记录
```

5. 生成表格：

```powershell
python tools\mouselog_align.py "D:\Videos\2026-12-02 12-35-10.mp4"
# 或整个目录
python tools\mouselog_align.py "D:\Videos"
```

输出 `2026-12-02 12-35-10.mouselog.xlsx`，包含 5 个 sheet：

| Sheet | 内容 |
|---|---|
| 对齐信息 | 帧数、fps、对齐方式、锚点误差、窗口起止（UTC）、手动偏移 |
| 逐帧 | 每帧一行：ΔX/ΔY、累计 X/Y、按键状态、本帧按下/松开、键盘事件 |
| 事件 | 窗口内每条输入：帧号、视频时间、原始时间戳、类型、对象、值、帧内偏移 |
| 每秒 | 每秒事件数、移动计数、左/右键次数、键盘次数 |
| 轨迹 | 累计 X/Y 折线图 |

依赖：Python 3.9+、`openpyxl`；读视频帧数需要 `opencv-python`（没有的话用 `--frames` / `--fps` 手动给）。

---

## 7. 校准（可选）

逐帧对齐本身不需要校准；如果发现“表里的左键按下”总比视频里的枪口火光早/晚固定几帧，用 `--offset-frames` 微调：

```powershell
python tools\mouselog_align.py "...\replay.mp4" --offset-frames 1
```

正数 = 把输入事件整体后移（表里落在更晚的帧）。先看「对齐信息」里的 `保存信号 - 最后帧 CTS (ms)`：正常在 20–80 ms（编码队列延迟），如果明显异常，说明 sidecar 走了退化路径。

也可以用面板热键「插入标记」在某个可见动作前按一下，再对照「事件」sheet 里的“标记”行和视频帧。

---

## 8. 配置

`%APPDATA%\obs-studio\plugin_config\obs-mouselog\config.json`：

```json
{
  "log_dir": "C:/Users/you/Videos/obs-mouselog",
  "game_exe": "KovaaK's-Win64-Shipping.exe",
  "only_foreground": true,
  "include_keyboard": true,
  "auto_start": false
}
```

面板上的勾选框会即时写回这个文件；改进程名后下一次“开始记录”生效。

---

## 9. 事件 CSV 格式

```
# obs-mouselog v1
# session=...
# start_unix_ns=...
# start_qpc_ns=...
# obs_version=31.1.1
# fps=60/1
t_ns,kind,code,value,dx,dy,flags
```

`kind`：

- `m` 移动：`dx/dy` 为 count；`flags=1` 表示绝对坐标设备（数位板/RDP）
- `b` 按键：`code` 1=L 2=R 3=M 4=X1 5=X2；`value` 1=按下 0=抬起；`dx/dy` 是同报告的位移
- `w` 滚轮：`code` 1=垂直 2=水平；`value`=滚动量
- `k` 键盘：`code` 扫描码（`0x100` 位表示 E0 前缀，`0x200` 表示 E1）；`value` 1/0
- `f` 焦点：`value` 1=进入游戏 0=离开
- `x` 标记：`code` 为标记序号

所有 `t_ns` 都是 QPC 单调时钟（`os_gettime_ns`），与 OBS 视频时间同一时基，可直接和 `cts` 比较。

---

## 10. sidecar 格式（`<视频>.mouselog.json`）

```json
{
  "version": 1,
  "replay": "D:/Videos/....mp4",
  "events_file": "D:/Videos/obs-mouselog/2026-.../events.csv",
  "session_dir": "...",
  "save_qpc_ns": 1700000000000000000,
  "save_video_time_ns": 1700000000000000000,
  "save_wall_unix_ns": 1700000000000000000,
  "last_frame_cts_ns": 1700000000000000000,
  "fps_num": 60, "fps_den": 1, "frame_interval_ns": 16666667,
  "max_time_sec": 20,
  "obs_version": "31.1.1",
  "video_packets": [{"pts": 0, "cts": 1700000000000000000}, ...]
}
```

---

## 11. 已知限制

- **Windows only**（Raw Input + OBS Windows 输出）。
- 采集频率取决于鼠标回报率：1000 Hz 鼠标约 1000 事件/秒；8000 Hz 鼠标 Windows 可能合并报告，面板里的 Hz 是实测值。
- 回放缓冲区设得很长（> 2 分钟）时，sidecar 只保留约 `240 × 秒数` 个视频包，超出部分脚本会用帧间隔外推，精度下降。
- 对齐精度是 ±0.5 帧（逐帧 CTS）；退化路径约 ±2 帧。
- 插件按 OBS 31.1.1 编译；OBS 31+ 一般可直接加载，更老的版本缺 `obs_output_add_packet_callback` 会加载失败。
- 保存回放时如果视频目录不可写，sidecar 会落到会话目录（面板会给出完整路径）。

---

## 12. 测试

```powershell
python tests\run_tests.py
```

合成一段 60 fps / 180 帧视频 + 1 kHz 事件 + 带 CTS 的 sidecar，验证：

- 左键按下落在第 60 帧；
- W 按下落在第 48 帧；
- 每帧 ΔX / 累计 X 与事件序列一致；
- `--offset-frames 1` 整体后移一帧；
- 没有 `video_packets` 时走退化的外推路径仍能出表。

---

## 13. 许可与致谢

GPL-2.0-or-later。`cmake/` 下的构建脚本来自
[obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate)（GPL-2.0），
仅做了最小改动。
