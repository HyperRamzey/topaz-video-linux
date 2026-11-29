# Changelog

All notable changes to this project, newest first. Each section matches a release tag.

## v0.2 — 2026-11-29

### Added

* `nvencodeapi64` and `nvcuvid` winelib modules (NVENC and NVDEC), vendored from
  SveSop's LGPL-2.1+ tree, built hermetically against the same Wine tree with
  `--wine-objdir`, and installed by CI into the release packages.
* `tools/rebuild-preview-dlls.sh --hw`: the 61-series player DLLs built with
  `--enable-ffnvcodec --enable-cuvid --enable-nvdec --enable-nvenc` against
  nv-codec-headers 13.1.15.0, so the preview player's `hwdec=auto-safe` selects
  `av1-nvdec-copy` and still falls back to libdav1d where AV1 NVDEC is missing.
* `run-topaz.sh` exports `PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True` by
  default (overridable; an empty value disables it), so Starlight 2/HQ and Hyperion 2
  fit on 12 GB cards when the desktop already holds a few GiB.

### Changed

* `nvcuda` mirrors up to eight host `cuGetExportTable` tables with 128 PE thunks each
  (previously 32 slots per table), covering the CUDA 12 worker table and cuFFT's
  context/object and object-walk tables.
* CI builds and packages five modules: the three CUDA bridges and the two codec
  modules. The bridges tarball now contains all five, and the wine packages install
  `nvencodeapi64`/`nvcuvid` under `/opt/wine-topaz/lib/wine`.
* Documentation corrected and extended: the app GPU line now reports
  `ComputeLevel: 1200 / CUDA ID: 0`, the export counts are 602/288/27, the launch
  environment table documents the allocator setting, and verification covers the
  Starlight hardware-encoder exports.

### Fixed

* CUDA 12 kernel launches: forwarding `c693336e-1121-df11-a8c3-68f355d89593` (worker
  table), `6bd5fb6c-5bf4-e74a-8987-d93912fd9df9` (cudart interface) and related tables
  lets torch/neuroserver enumerate and launch kernels; the unix side reproduces the
  implicit primary-context attach that cudart relies on.
* cuFFT plan setup: `21318c60-9714-3248-8ca6-41ff7324c8f2` (context/object) and
  `6e163fbe-b958-444d-835c-e182aff1991e` (object walk) are forwarded, with the
  object-walk slot re-entered through a SysV -> Win64 callback adapter. The host calls
  the callback as `(out, function, node)`; swapping the last two arguments makes the
  next `cuFuncGetAttribute` fail with `CUDA_ERROR_INVALID_HANDLE` and cuFFT report
  `CUFFT_INTERNAL_ERROR`.
* Hardware encode and decode: `h264_nvenc`, `hevc_nvenc`, `av1_nvenc` and `av1_cuvid`
  work through the codec modules. AV1 NVDEC is bit-exact against libdav1d, and the
  preview player uses `av1-nvdec-copy`.

### Verified

* UI-driven Starlight (`astra`, model id `slm-1`) exported 15-frame 1920x1080 files in
  H.264/High, HEVC/Main and AV1/Main with `h264_nvenc`, `hevc_nvenc` and `av1_nvenc`;
  `ffprobe` reports the matching encoder tags and all three decode with exit 0.
* fp32 `torch.fft` plans (fft2/rfft2/fftn/rfftn at 64x64 and 720x1280) build and run on
  the GPU through the bridge.

## v0.1.3 — 2026-11-28

### Added

* Prebuilt wine packages from CI: a Debian package, a portable `.tar.zst`, and a
  `PKGBUILD`; plus a bridges tarball with the three CUDA bridge modules.
* `install.sh` and `docs/install.md`, automating prefix setup, `vcrun2022`, the MSI
  install, the QML repack and the stale cache cleanup.

### Changed

* README reports the TensorRT results measured in `docs/PERFORMANCE.md` section 10.
* The Wine revision is pinned by commit `c9afae1`, because the `wine-11.22` tag moved.
* `run-topaz.sh` accepts `TOPAZ_WINE`/`TOPAZ_PREFIX` and an installed wine tree.
* Project license: LGPL-2.1-or-later, with third-party exceptions.

## v0.1.0 — 2026-11-28

Initial release: Wine patches for the MSI product code, bridge module registration, the
D3D11 NULL-output crash and the winex11 composite fix; the `nvcuda`, `nvrtc` and
`cudart` bridges; the QML repack patches; setup and performance documentation; and the
TensorRT tile profiles. Install, launch, export and the in-app benchmark work.
