# Performance — Topaz Video AI 1.7.2 under Wine

Evidence record for model throughput on the reference machine plus operator-supplied
native-Windows numbers. Wine figures come from `work/` and the app's benchmark dialog;
native figures are not reproducible from this tree. Inferences are marked **(inference)**.

**Bottom line (updated 2026-11-28):** §10 supersedes the ONNX/DML numbers below. With the
nvcuda export-table bridge in place, TensorRT is used for every target model that ships a TRT
net: Nyx XL 1.86, Nyx 7.2, Nyx High Fidelity 7.4 (was 2.0 on fp32 ONNX), Proteus Natural 2X
5.2, Hyperion HDR 18.9 fps at 1920x1080. Against the native RTX 5070 rows (v1.3.0: Nyx XL
1.72, Nyx 10.11, Proteus Natural 6.81, Hyperion 23.81) the bridged build sits at 0.71-1.27x.
The 0.21 fps Nyx XL figure below is the pre-bridge ONNX/DML baseline.

## 1. Test system

| Item | Value | Evidence |
|---|---|---|
| CPU / RAM | AMD Ryzen 7 5700X3D, 8C/16T, AVX2, no VNNI; 54.8 GB | `work/prof_nxl.log:63,65` |
| GPU | NVIDIA GeForce RTX 5070, 11.94 GB reported | `work/prof_nxl.log:60` |
| OS | CachyOS/Arch, kernel 7.3.6-1-cachyos; Wine reports guest Windows 10.21 | this session, `work/prof_nxl.log:62` |
| Wine / prefix | 11.22 (`c9afae1`) built at `/home/sanjxz/work/wine-build/wine-master`; prefix `/home/sanjxz/Faugus/default`; patches 0001-0006 (0001-0004 Wine-side, 0005-0006 QML) | `README.md:15`, `PATCHES.md` |
| Graphics | vkd3d-proton D3D12; DXGI adapter via `WINE_D3D_CONFIG=renderer=vulkan` | `README.md:146`, `run-topaz.sh:55` |
| App | Topaz Video AI 1.7.2; engine log `2.0.40-enterprise+1`, `AIEngine mode: Normal 3.8.32` | `work/bench_done.png`, `work/prof_nxl.log:19,21` |

The benchmark-era engine reports the GPU as `NVIDIA GeForce GTX 470`
(`work/prof_nxl.log:60`), a wined3d name guess; the later nvcuda probe reports
`NVIDIA GeForce RTX 5070` (`work/trt_probe1.log:177`). CUDA identity is `-1` in both.

## 2. Method

### 2.1 CLI harness

From the Wine build directory, so `./wine` is the patched build:

```bash
cd /home/sanjxz/work/wine-build/wine-master
WINEPREFIX=/home/sanjxz/Faugus/default WINE_D3D_CONFIG=renderer=vulkan \
TVAI_MODEL_DIR='C:\ProgramData\Topaz Labs LLC\Topaz Video\models' \
TVAI_MODEL_DATA_DIR='C:\ProgramData\Topaz Labs LLC\Topaz Video\models' \
TVAI_ALWAYS_LOG=1 ./wine "C:\Program Files\Topaz Labs LLC\Topaz Video\ffmpeg.exe" \
  -nostats -hide_banner \
  -f lavfi -i "color=c=red@0.8:duration=0.2:rate=100:size=1920x1080" \
  -vf "tvai_up=model=alq-13:scale=1:device=0:vram=1:instances=0" -f null -
```

Interpolation uses `tvai_fi` (e.g. `tvai_fi=model=aion-1:rdt=-0.001:slowmo=16:device=0:
vram=1:instances=0`). The 20-frame clip goes to the null muxer, so the final `frame=` line
measures model throughput with no encode cost. `TVAI_ALWAYS_LOG=1` interleaves the engine
log; `elapsed=` is whole-process wall time including model load and DirectML setup. Model
IDs (`.../models/benchmarks.json`): `alq-13` Artemis, `nyx-2` Nyx, `nxl-1` Nyx XL,
`aion-1` Aion 16X, `hyp-1` Hyperion HDR, `apf-1` Apollo Fast, `pnat-1` Proteus Natural.

### 2.2 In-app benchmark

Process -> Benchmark (Ctrl+B), settings from preferences: `device: 0  vram: 1  instances: 0`,
input 1920x1080, build 1.7.2 (`work/bench_done.png`). The dialog spawns one `ffmpeg.exe` per
`benchmarks.json` entry, sequentially; the final run is 26 processes, numbered 0-25
(`.../logs/2026-11-28-00-10-58-Main.tzlog:828-1000`). Patch 0006 forces `instances=0`
because `instances=1` drops the DirectML device (`DXGI_ERROR_DEVICE_REMOVED`, ffmpeg exit 3)
and retries crashed entries (`PATCHES.md` §0006).

Dialog fps is inference-loop throughput, not process wall time: it excludes most model-load
and start/stop cost. Artemis took 8.463 s end-to-end (`tzlog:828,838`) while the dialog
reports 4.06 fps (4.93 s for 20 frames); the ~3.5 s difference is startup/first-frame cost
**(inference)**. For Nyx XL both agree: 20 / 95.084 s = 0.210, dialog 0.21.

## 3. Measured results — Wine 11.22, RTX 5070

Dialog values from the completed Benchmark dialog (`work/bench_done.png`,
`work/bench_done_crop.png`); wall times from tzlog process start/exit pairs.

| Benchmark row | Model | Dialog fps | Wall clock | 20 frames / wall | Note |
|---|---|---:|---:|---:|---|
| Artemis 1X | alq-13 | **4.06** | 8.463 s | 2.36 fps | `prof_alq.log:202`: `fps=2.4`, `elapsed=0:00:08.31` |
| Nyx 1X | nyx-2 | **1.96** | 15.547 s | 1.29 fps | dialog excludes ~5 s setup **(inference)** |
| Nyx XL 1X | nxl-1 | **0.21** | 95.084 s | 0.210 fps | matches `prof_nxl.log:202`: `fps=0.2`, `elapsed=0:01:44.63` |
| Aion 16X | aion-1 | **10.82** | 67.819 s | 0.295 input fps | ~305 output frames (16x); ~40 s setup excluded **(inference)** |
| Hyperion HDR 1X | hyp-1 | **30.93** | 2.338 s | 8.55 fps | dialog excludes ~1.7 s startup **(inference)** |
| Apollo Fast 4X | apf-1 | **19.67** | 5.698 s | 3.51 input fps | 80 output frames; 14.0 output fps wall **(inference)** |
| Proteus Natural 2X | pnat-1 | **0.73** | 29.707 s | 0.673 fps | dialog excludes ~2.3 s setup **(inference)** |

Aion is from the completed dialog; the 00:24 screenshot still shows that row as `... fps`
with the header `Benchmarking...`, though the process had exited 0 at 00:22:24 (`tzlog:1000`).

## 4. Native Windows reference (operator-supplied)

Same Benchmark dialog on native Windows. **App versions differ from the 1.7.2 used here**,
and model revisions ship with the app, so these are reference points, not a controlled A/B.

| GPU | App | Nyx XL | Nyx | Nyx Fast | Artemis 1X/2X/4X | Rhea | RXL | Hyperion | Apollo Fast | Chronos | Aion |
|---|---|---:|---|---:|---|---:|---:|---:|---:|---:|---:|
| RTX 5070 | 1.3.0 | 1.72 | 10.11/9.12 | 24.10 | 22.77/10.59/2.77 | 3.09 | 3.04 | 23.81 | 31.01 | 18.74 | — |
| RTX 4080S | 1.3.0 | 2.07 | — | — | — | — | — | — | — | — | 35.47 |
| RTX 5080 | 1.3.0 | 2.41 | — | — | — | — | — | — | 82.05 | — | 47.07 |
| RTX 3080 Ti | 1.0.4 | 20.83* | — | — | — | — | — | — | — | — | 34.15 |

`*` v1.0.4 shipped a much lighter Nyx XL model; 20.83 is **not comparable** to `nxl-1` and
is excluded from all ratios.

## 5. Gap to native

Same GPU (RTX 5070), Wine 1.7.2 vs native 1.3.0, ratio = native / Wine:

* **Nyx XL: 1.72 / 0.21 = 8.2x slower.** Nyx 1X/2X 5.2x/5.0x; Nyx Fast 5.0x.
* Artemis 1X/2X/4X: 5.6x / 3.6x / 2.3x — the gap shrinks as the model gets heavier.
  Rhea 4.6x; RXL 4.3x.
* Apollo Fast 1.6x; **Hyperion 0.77x (Wine faster)**; Chronos 16x (likely a model revision).
* Aion: no 5070 native number; vs the 4080S 3.3x and the 5080 4.4x (cross-GPU, indicative).

The 8.2x spans two app versions; a native RTX 5070 run of **1.7.2** is the missing control.

## 6. Profiling observations

### 6.1 Device identity and backend selection (`work/prof_nxl.log`)

```
:60   0 Device Id: 0 Name: NVIDIA GeForce GTX 470 VRAM: 11.9404 GB ...
:70   Serial 00000000000003f5 ComputeLevel: 0 CUDA ID: -1 Visible: 1 Legacy: 0
:91    MB TYPE tensorrt mbt 256 ignore backends 0 ignore 0
:94   Available Backends 36
:95   Backends [32,4] for device 0 possible backends 0
:123  Make backend 40 input size 1920x1080 block 288x288 onnx device 0 memory 1
:144  DML with device: 0
```

`ComputeLevel: 0` and `CUDA ID: -1` mean the engine rejects the CUDA device, so
CUDA/TensorRT is never selected. The log maps onnx to mbt 32 and openvino to mbt 4
(`:87-92`); `Available Backends 36` is 32+4, and TensorRT's 256 is absent **(inference)**.
The selected backend is `onnx` on ONNX Runtime DirectML with a direct command list (`:143`).
The later nvcuda probe (`work/trt_probe1.log:177-261`) enumerates `RTX 5070` but still has
`CUDA ID: -1`, `Backends [32,4]`, `Make backend 4 ... onnx` and `DML with device: 0`: fixing
the name does not move inference off DirectML.

**Superseded.** These measurements predate the export-table forwarding. The same app line now
reports `ComputeLevel: 1200 CUDA ID: 0`, and the TensorRT results in §10 are the current
measurement.

### 6.2 Tiling and block size

Nyx XL uses 288x288 blocks, 32 px overlap, at 1920x1080 (`work/prof_nxl.log:122-123`; size
encoded in `nxl-v1-fp16-8x288x288-ox.tz3`, `:133`) — at least 7x4 tiles per frame, more with
overlap, so hundreds of tile inferences per 20-frame clip. Artemis `alq-13` uses 672x576
blocks, 48 px overlap (`work/prof_alq.log:124-125`): fewer, larger tiles.

### 6.3 GPU telemetry (`work/smi_nxl.csv`, 200 samples, no header)

Columns are utilisation, memory utilisation, VRAM, power, SM clock. The capture is bimodal:

```
lines 40-41   100 %, 14 %, 6419 MiB, 148.82 W, 2857 MHz
lines 120-121   7 %,  2 %, 1164 MiB,  31.17 W, 2820 MHz
```

Phase means: 90.9% / 5967 MiB / 137.8 W (lines 1-105) and **7.75% / 1173 MiB / 31.0 W**
(lines 106-200). The second matches Nyx XL's ~1.16 GiB and 27-31 W; the first (6 GiB,
148 W) is a different workload in the same capture. The summary records ~80.8% average at
27-31 W and ~1146 MiB; both can be true because `utilization.gpu` counts kernel-resident
time, not SM occupancy, and bursty kernels alias at 1 Hz **(inference)**. Either way, ~30 W
and ~1.1 GiB versus ~148 W saturated means many short, low-occupancy dispatches **(inference)**.

### 6.4 Aion stability

Aion 16X crashed with `-1073741819` (0xC0000005) at 23:42:19 and 00:01:16
(`logs/2026-11-27-23-22-56-Main.tzlog:1108`, `logs/2026-11-27-23-50-54-Main.tzlog:999`);
the final run exited 0 at 00:22:24 (`tzlog:1000`). Patch 0006 retries non-zero entries up to
three times, so 10.82 is a successful-run measurement, but it is the least stable row.

## 7. Not yet explained

1. **The 8.2x Nyx XL gap** mixes app version (1.7.2 vs 1.3.0), model revision and backend
   (DirectML vs CUDA/TensorRT). Backend is the leading hypothesis because the engine shows
   `CUDA ID: -1` and only onnx/openvino backends, but it has not been isolated.
2. **GPU idleness.** 27-31 W and ~1.1 GiB over 95 s means the limit is not FLOPs or VRAM.
   Candidates: per-tile dispatch overhead, one serialized queue, host-side copies or ONNX
   Runtime/DML synchronization **(inference)**.
3. **Chronos 16x, the Hyperion inversion and the ~80.8% vs 7.75% telemetry disagreement**
   remain unexplained; model revision is the likely cause for the first two, and a headed
   high-frequency `nvidia-smi dmon` capture is needed for the third.
4. **The native reference is 1.3.0.** Every §5 ratio carries that confound.

## 8. Next experiments

1. **Native 1.7.2 control** on a Windows RTX 5070, same dialog and settings: turns the 8.2x
   into a backend-only comparison. Highest-value single measurement.
2. **TensorRT backend availability.** TensorRT is advertised (`mbt 256`) but never appears in
   the possible backends. With the nvcuda bridge enumerating the RTX 5070, check whether
   TensorRT-RTX can build engines from the shipped `.tz3` ONNX files and whether the log can
   say `Make backend ... tensorrt`. Success: a backend line other than `onnx` plus a
   measurable `nxl-1` fps change.
3. **DML tuning.** Re-test `instances>0` after fixing the device-removed path; try `vram`
   and any ONNX Runtime DML execution-mode options the bundled build exposes, with
   `instances=0` as the control.
4. **Block-size scaling.** Compare 288x288 (`nxl-1`) with 672x576 (`alq-13`) per output
   pixel, and 960x540 vs 1920x1080 on the same model. If throughput scales with tile count
   rather than pixel count, per-dispatch overhead is confirmed.
5. **Instrumentation and fine-grained telemetry.** Timestamp model load, DML session
   creation and first/last frame to confirm the dialog's exclusion window; run
   `nvidia-smi dmon` at 100 ms during one Nyx XL run, correlated with the app log.

## 9. Evidence index

| Path | Contents |
|---|---|
| `work/prof_nxl.log` | Nyx XL CLI run: device/backend, 288x288 block, `fps=0.2`, `elapsed=0:01:44.63` |
| `work/prof_alq.log` | Artemis `alq-13` CLI run: 672x576 block, `fps=2.4`, `elapsed=0:00:08.31` |
| `work/aion_real.log`, `work/aion_testsrc.log` | Aion pipelines; `frame=305`, `fps=6.8` on the 20-frame 16X clip |
| `work/smi_nxl.csv` | 200-sample nvidia-smi capture, two utilisation/power phases |
| `work/bench_done.png`, `work/bench_done_crop.png` | 1.7.2 Benchmark dialog: settings and visible fps rows |
| `work/trt_probe1.log` | Later nvcuda probe: RTX 5070 name, still `CUDA ID: -1`, onnx/DML |
| `/home/sanjxz/Faugus/default/drive_c/users/sanjxz/AppData/Roaming/Topaz Labs LLC/Topaz Video/logs/2026-11-28-00-10-58-Main.tzlog` | Final in-app benchmark: 26 ffmpeg processes, commands and start/exit times |
| `.../logs/2026-11-27-23-22-56-Main.tzlog`, `.../logs/2026-11-27-23-50-54-Main.tzlog` | Earlier benchmark attempts, Aion access-violation exits |
| `PATCHES.md` §0006; `README.md` | `instances=0`/retry rationale; Wine build and prefix configuration |

## 10. TensorRT bridge results — 2026-11-28

Sections 1-9 measured a build in which `cuGetExportTable` was answered by a stub: TensorRT
could not deserialize engines and every model fell back to ONNX Runtime. The nvcuda bridge now
forwards the host driver's UUID-keyed export tables to the PE side (mechanism in `RE-NOTES.md`),
and every target that ships a TRT net builds or loads one. The same machinery, with 128 PE
thunks per table over eight tables and a SysV callback adapter for cuFFT's object-walk slot,
also gives torch/neuroserver working kernel launches and fp32 FFT plans.

### 10.1 Measurements

Same command shape as §2.1: 1920x1080 lavfi input, `device=0`, `vram=1`, `instances=0`, wall
time is ffmpeg's `elapsed` (includes engine load). 200 frames unless noted.

| Model | Backend | Block | Wall | fps |
|---|---|---|---|---|
| Nyx XL 1X (`nxl-1`) | TRT fp16, batch 8 | 416x576, 5x2 tiles | 107.68 s | 1.86 (2.18 excl. 16.0 s load) |
| Nyx 1X (`nyx-2`) | TRT fp16 | 1024x1088 | 27.68 s | 7.2 |
| Nyx High Fidelity 1X (`nyx-3`) | TRT fp16, after §10.2 | 1024x1088 | 26.96 s | 7.4 (was 2.0 on onnx fp32, 99.82 s) |
| Hyperion HDR 1X (`hyp-1`) | TRT fp32 | 1024x1088 | 5.29 s / 100 frames | 18.9 |
| Proteus Natural 2X (`pnat-1`) | TRT fp16 | 672x576 | 38.51 s | 5.2 |
| Aion (`aion-1`, tvai_fi slowmo 2) | onnx16 | 992x1088 | 45.11 s / 100 in→199 out | 4.4 output fps |

First-request engine builds: nxl 416x576 19.4 s, nyx-2 10.6 s, pnat 5.6 s, hyp 1.0 s; later runs
hit `models/jitRTCache` (~1.4 GiB) in 1-3 s.

### 10.2 Nyx High Fidelity was running on the wrong backend

`nyx-3.json` ships TensorRT `capabilities [705,806,809]` — the only TRT manifest in the install
that omits `1200`, so on sm_120 the backend is filtered out and the model falls back to the fp32
ONNX net. Adding `1200` (the only persistent manifest change this session; vendor copy is
`nyx-3.json.orig`) yields `MB TYPE tensorrt`, downloads the 50 MB fp16 net, and moves 2.0 → 7.4
fps. Largest single win of the session.

### 10.3 Nyx XL ceiling — no configuration remains

- The server serves exactly two fp16 nets, 288x288 and 576x416; probes for 384x480, 576x672,
  1024x1088, 672x576, 16x/4x batch and fp32 variants all return 404, and the R2 bucket is not
  publicly listable. 416x576 (10 tiles/frame) beats 288x288 (40 tiles) 1.86 vs 1.51 fps.
- The GPU is saturated during a run: 100% utilization, 181 W, 2857 MHz, 9.4 GiB.
- `instances` is inert for TRT models because `parallel: 0` clamps the backend count to 1.
  Raising `parallel` to 1 with `instances=1` produced `INSTANCES 2` but was slower (112.87 s
  vs 107.68 s) — two engines each get 5 of the 10 tiles and underfill the batch-8 pipeline.
- `baseQueueSize` 24 vs 12: 105.51 vs 107.68 s (noise); `vram` is not in the block math.
- Conclusion: ~1.9-2.2 fps is this model's cost on the RTX 5070; nothing in the manifest,
  tile list, queue or instance path changes it.

### 10.4 The 3080 Ti Nyx XL outlier

The operator's reference set has one row 10x the others: RTX 3080 Ti, Nyx XL 1X = **20.83 fps**
(app v1.0.4, `device -2`, `instances 1`) against 2.41 (5080), 2.07 (4080S), 1.72 (5070) at
v1.3.0. It cannot be a real execution of nxl-1:

- Topaz's own v1.0.4 thread reports **0.394 fps** for real Nyx XL rendering, and Topaz staff
  confirm the model's performance is under investigation
  (`community.topazlabs.com/t/fps-estimate-and-remaining-time-inaccurate-for-nyx-xl-model/99493`).
- On that same 3080 Ti, every other row tracks the other cards; only Nyx XL is off by 10x.
- The nxl net is 577 MB of fp16 weights, ~19x Nyx's 31 MB. 20.83 fps would make the XL model
  about twice as fast as Nyx (12.20 fps) on the same GPU, which a model that size cannot do.
- Most likely cause: that benchmark row did not execute the model on that run (failed load /
  pass-through, or a mis-timed entry) — a Topaz benchmark artifact, not a configuration to copy.

Our 2.18 fps steady state already exceeds the native 5070 row (1.72) by 27% and is within 10%
of the 5080 (2.41).

### 10.5 Aion

- There is no TRT net for it (`fp16-ox.tz` plus base `aiob-1` only). Adding a `tensorrt` backend
  block to `aion-1.json` (with caps, `batchSize` and `pixelsPerGB`) is ignored by videoai at
  backend enumeration — no engine is attempted. Reverted to vendor.
- onnx16 is GPU-bound (100% utilization, 140 W) at ~4.4 output fps for slowmo 2.
- `instances=1` builds 3x2 backends and dies during init (the FrameCache race in
  `work/agent-tile-notes.md` §3), so it is not a lever.

### 10.6 3840x2160 input

Same harness, 100 frames (`work/bench_cli.sh -m nxl-1,nyx-3,hyp-1,pnat-1 -n 100 -s
3840x2160`), aion 50 input frames at slowmo 2:

| Model | Block used | Tiles | Wall | fps |
|---|---|---|---|---|
| Nyx XL | 416x576 | 40 (10x4) | 206.15 s | 0.50 |
| Nyx High Fidelity | 1024x1088 | 12 (4x3) | 66.09 s | 1.51 |
| Nyx High Fidelity (672 preset) | 672x576 | 28 (7x4) | 50.79 s | **1.97** |
| Hyperion HDR | 1024x1088 | 12 (4x3) | 16.34 s | 6.12 |
| Hyperion HDR (672 preset) | 672x576 | 28 (7x4) | 18.40 s | 5.43 |
| Proteus Natural 2X | 672x576 | 24 (6x4) | 61.07 s | 1.64 |
| Aion (slowmo 2) | 1024x768 | 12 | 110.27 s / 50 in→99 out | 0.90 output |

The tile optimum flips with resolution because tiles are spread across the frame with a
model-specific overlap (48 px default, 32 px for nxl): at 4K a 1024x1088 tile pads 13.4 Mpx
of model work for a 8.3 Mpx frame, while 672x576 pads 10.8 Mpx. For nyx-3 that 19% pixel
saving beats the 2.3x inference count (1.97 vs 1.51 fps). At 1080p the same swap is worse
(5.2 vs 7.4 fps) because pixel totals are near-equal and inference count dominates. Hyperion
is the opposite — its per-inference cost is tiny, so 1024x1088 stays best at 4K.

**4K preset for Nyx High Fidelity** (default remains the vendor list, which is best at 1080p):

```python
python3 - <<'EOF'
import json
p = r"<prefix>/drive_c/ProgramData/Topaz Labs LLC/Topaz Video/models/nyx-3.json"
d = json.load(open(p))
d["backends"]["tensorrt"]["scales"]["1"]["blocks"] = [672, 576]
json.dump(d, open(p, "w"), indent=4)
EOF
```

Nyx XL has no alternative: 416x576 is the only sane tile (288x288 was 20% slower at 1080p and
pads 17% more pixels at 4K), and its 4K cost scales linearly with pixel count (0.50 vs 2.18
fps for 4.4x the pixels), so it is compute-bound at both resolutions.

### 10.7 Evidence

`work/trt_probe13.log` (nxl 288), `trt_probe15.log` (nxl 416x576), `trt_probe16.log` (nxl 288,
200 frames), `trt_probe23.log`/`trt_probe24_nyx2_util.log` (nyx-2), `trt_probe28.log` (nyx-3
baseline), `trt_probe30_nyx3_cached.log` (§10.2), `trt_probe19.log` (hyp), `trt_probe26.log`
(pnat), `trt_probe32.log` (aion), `trt_probe34_nxl_par1.log` (§10.3 parallel test).
4K: `work/bench_results_4k.csv` and `work/bench_logs/*` for the harness sweep;
`trt_probe36` (nxl), `trt_probe37/38` (nyx-3 672 preset, build + cached), `trt_probe39` (hyp
672), `trt_probe40` (nyx-3 672 at 1080p), `trt_probe41` (aion).
