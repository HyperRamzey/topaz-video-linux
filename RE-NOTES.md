# Topaz Video 1.7.2 — reverse engineering notes

Binary: `C:\Program Files\Topaz Labs LLC\Topaz Video\Topaz Video.exe` (72,408,656 B, PE32+ x86-64)
IDA database: `Topaz Video.exe.i64` (idalib instance, analysis of 408,475 strings — js)

## 1. GPU stack inventory (what actually does the compute)

| DLL | Size | Role |
|---|---|---|
| `tensorrt_rtx_1_5.dll` | — | NVIDIA **TensorRT for RTX 1.5**, the inference engine |
| `tensorrt_onnxparser_rtx_1_5.dll` | — | TRT ONNX parser (imports only KERNEL32, dbghelp) |
| `onnxruntime.dll` / `onnxruntime-patched.dll` | 21.6 MB | ORT build, no CUDA/TRT static imports |
| `DirectML.dll` | 18.5 MB | DirectML EP |
| `openvino_onnx_frontend.dll` | — | OpenVINO ONNX frontend |

The app exe itself has **zero** `cu*` imports and no `nvcuda`/`cudart`/`tensorrt` strings:
all GPU work is delegated to the two TensorRT DLLs (loaded at runtime).

## 2. TensorRT-RTX's CUDA surface — the bridge contract

`llvm-readobj --coff-imports tensorrt_rtx_1_5.dll`:

    KERNEL32.dll   188       ntdll.dll   7      ADVAPI32.dll  6
    nvcuda.dll      19       USER32.dll  1      SHELL32.dll   1      ole32.dll 1

So TRT-RTX talks **directly to the CUDA driver API** (`nvcuda.dll`). No cudart,
no cuBLAS, no cuDNN in the tree at all.

### Statically imported from nvcuda.dll (19)

    cuCtxGetCurrent        cuCtxGetDevice        cuCtxPopCurrent_v2    cuCtxPushCurrent_v2
    cuDeviceGetAttribute   cuFuncSetAttribute    cuGetErrorString      cuLaunchKernel
    cuMemAlloc_v2          cuMemFree_v2          cuMemcpyAsync         cuMemcpyDtoH_v2
    cuMemcpyHtoD_v2        cuMemsetD8Async       cuModuleGetFunction   cuModuleLoadDataEx
    cuModuleUnload         cuStreamDestroy_v2    cuStreamSynchronize

### Resolved dynamically (183 distinct `cu*` names in .rdata strings)

Includes `cuInit`, `cuDriverGetVersion`, `cuDeviceGet/GetCount/GetName`, `cuCtxCreate_v2`,
`cuCtxDestroy_v2`, `cuCtxSetCurrent`, `cuCtxSynchronize`, `cuStreamCreate`, `cuEvent*`,
`cuMemAllocAsync`, `cuMemPool*`, `cuMemcpy2D/3D*`, `cuLink*`, `cuTensorMap*`, … plus the
three dispatch entries **`cuGetProcAddress`**, `cuGetExportTable`, `cuDriverGetVersion`.

`cuGetProcAddress` is the critical one: TRT looks functions up by name *and* by
`cudaVersion`, so the replacement `nvcuda.dll` must serve PE-callable thunks from it —
a raw Linux function pointer is **not** callable from PE code (Win64 ABI ≠ SysV ABI:
rcx/rdx/r8/r9 + shadow space vs rdi/rsi/rdx/rcx/r8/r9).

### NVRTC is required too

TRT-RTX JIT-compiles SASS at engine build time:

    nvrtc64_%d_0.dll        (dlopen'ed by name, version substituted at runtime)
    FORT SASS compilation requires CUDA >= 11.0, but NVRTC version is %d.
    SDPA backward SM10x engine requires CUDA toolkit >= %d, but found NVRTC version %d.
    Failed to query CUDA driver version. Please check Nvidia GPU driver installation.
    Insufficient driver version--see documentation for minimum requirements

So a second bridge DLL (`nvrtc64_<ver>_0.dll` → host `libnvrtc.so`) is needed for
real engine builds, not just inference.

## 3. Host side (CachyOS, this machine)

    GPU            NVIDIA GeForce RTX 5070, driver 620.73.04 (open kernel module)
    libcuda        /usr/lib/libcuda.so.1 -> libcuda.so.620.73.04  (exports cuGetProcAddress,
                   cuInit, cuLaunchKernel, cuModuleLoadDataEx — verified with nm -D)
    CUDA toolkit   /opt/cuda  (libnvrtc.so.13 -> 13.5.37)

## 4. Why the app reports a bogus GPU

App log (`.../AppData/Roaming/Topaz Labs LLC/Topaz Video/logs/*-Main.tzlog`):

    Available GPU LIST
    0 Device Id: 0 Name: NVIDIA GeForce GTX 470 VRAM: 11.9404 GB ... CUDA ID: -1
    GPU Stuff: 860 windows {"computeLevel":0,"cudaId":-1,"gpuName":"NVIDIA GeForce GTX 470", ...}

`cudaId:-1` = no CUDA device. Wine ships **no** `nvcuda` implementation at all
(`ls dlls | grep nvcuda` empty in wine-11.22 master), and the prefix disables it
(`~/Faugus/default/user.reg:890: "nvcuda"="disabled"`). The "GTX 470" name + driver
`9.21.13.9135` (= 391.35, a 2013 driver) is the app's own fallback record.

## 5. QML resources (for the window gate, work in progress)

* `/mainapp/TMainApp.qml` is compiled by **qmlcachegen** (RTTI names in the image:
  `_mainapp_TMainApp_qml@QmlCacheGeneratedCode`), so its source is not a plain blob.
* 156 QML sources *are* stored uncompressed and were dumped to
  `/mnt/aosp/Projects/topaz-linux/qml-dump/` (`blob_<addr>.qml`).
* `LoginProgramInterface.qml` (6,985 B) documents the auth design: login runs in an
  external `login` program shipped in the app dir, and the app doubles as an
  ffmpeg CLI filter.
* qmldir blob at 0x1400D0C63: `module mainapp / typeinfo mainapp.qmltypes / prefer :/mainapp/`.

## nvcuda bridge: status and evidence

### What it is
`dlls/nvcuda` in the wine tree (`~/work/wine-build/wine-master`), source kept here in
`nvcuda/`. Wine had no nvcuda implementation; this is a PE module plus a wine unixlib:

* PE side exports one thunk per CUDA driver entry point (602 exports, generated by
  `parse_cuda.py` + `gen_bridge.py`) and marshals arguments into `uint64_t` slots that it
  hands to the unix side through `__wine_unix_call`.
* Unix side (`nvcuda_unix.c`, marked `#pragma makedep unix`) `dlopen`s `libcuda.so.1`,
  `dlsym`s the requested symbol and calls it with the marshalled arguments.

Two mechanisms are not generated:

* `cuGetProcAddress` returns **PE thunks** obtained from `GetProcAddress(nvcuda.dll)`, never
  host pointers: a Linux function pointer cannot be called from PE code (Win64 uses
  rcx/rdx/r8/r9 plus 32-byte shadow space, SysV uses rdi/rsi/rdx/rcx/r8/r9).
* `cuParamSetf` / `cuTexRefSetMipmapLevelBias` take a by-value `float`, which travels in an
  XMM register and cannot ride an integer slot, so they use a second unix call
  (`NVCUDA_UNIX_INVOKE_F32`) with the float carried in the params struct.

### Build integration details (learned the hard way)
* `pe/nvcuda_cuda_abi.h` is **generated** from `cuda.h` so the wine module builds without the
  host CUDA headers. makedep resolves includes itself during `config.status`, and does not
  apply `EXTRAINCL` to PE sources, so an `#include "cuda.h"` there fails configure.
* makedep decides PE vs Unix by the source pragma `#pragma makedep unix`, not by including
  `config.h` and not by a `unix/` path. Without the pragma the file goes to the mingw
  compiler, where `dlfcn.h` does not exist.
* wine's `.spec` `long` is word sized (4 bytes on i386, 8 on win64) and `int64` is always 8,
  so `size_t` / `CUdeviceptr` must be declared `long`. Declaring them `int64` makes the
  i386 stdcall decoration `@N` disagree with the C prototype and the link fails with
  `undefined reference to cuXxx@N`.
* `CUdeviceptr` is word sized per cuda.h (`unsigned long long` on 64-bit addresses,
  `unsigned int` on 32-bit), i.e. `uintptr_t`.
* Name lists scraped from `tensorrt_rtx_1_5.dll` are incomplete: a `strings` scan finds 648
  `cu*` names and the first pass captured 184, missing `cuInit`. The export surface is now
  generated from every entry point `cuda.h` declares (602 resolvable), so a scrape gap can
  no longer leave a hole.

### Verified behaviour (fresh runs, `WINEPREFIX=/home/sanjxz/Faugus/default`)
Device enumeration through the bridge (`probe/cudaprobe.exe`):

    nvcuda.dll loaded at 00006F74324E0000
    cuInit(0) -> 0
    cuDriverGetVersion -> rc=0 version=13050
    cuDeviceGetCount -> rc=0 count=1
    cuDeviceGet(0) -> rc=0 handle=0
    cuDeviceGetName -> rc=0 name="NVIDIA GeForce RTX 5070"
    cuDeviceTotalMem -> rc=0 bytes=12406095872
    cuGetProcAddress(cuMemAlloc_v2) -> rc=0 fn=00006F74324EAC50 status=0

Real GPU execution (`probe/gputest.exe`: context -> PTX module -> kernel launch -> readback):

    cuCtxCreate_v2 -> rc=0
    cuModuleLoadDataEx(PTX 987 bytes) -> rc=0
    cuModuleGetFunction(double_it) -> rc=0
    cuMemAlloc_v2 -> rc=0/0 d_in=1000e801000 d_out=1000e800000
    cuMemcpyHtoD_v2 -> rc=0
    cuLaunchKernel(1024 threads) -> rc=0
    cuCtxSynchronize -> rc=0
    cuMemcpyDtoH_v2 -> rc=0
    VERIFY: 1024/1024 elements correct (sample out[0]=1.000000 out[1023]=2047.000000)
    RESULT: PASS

`probe/native/native_gputest.c` is the control: the same sequence linked straight against
`libcuda.so.1` on the host. The first version of the test reported zeros in both the bridge
and the control, which proved the bridge innocent and the test wrong: the kernel argument
`n` was declared in a block that ended before `cuLaunchKernel`, so the kernel received a
dangling stack pointer and wrote nothing.

## nvrtc bridge (needed by TensorRT-RTX JIT)

TensorRT-RTX builds the string `nvrtc64_%d_0.dll` from the driver version and
`LoadLibrary`s it (strings in `tensorrt_rtx_1_5.dll`: `nvrtc64_%d_0.dll`,
`nvrtcCreateProgram`, `nvrtcCompileProgram`, `nvrtcGetPTX*`, `nvrtcGetCUBIN*`,
`nvrtcGetProgramLog*`, `nvrtcVersion`, `nvrtcGetErrorString`). The host has NVRTC
(`/opt/cuda/lib/libnvrtc.so.13 -> 13.5.37`), so the bridge is the same pattern as
nvcuda: PE thunks -> `__wine_unix_call` -> `dlopen`/`dlsym`.

Module: wine tree `dlls/nvrtc64_130_0` (`MODULE = nvrtc64_130_0.dll`), source in
`nvrtc/`. 27 exports generated from `nvrtc.h`.

### Details that cost time
* The wine module directory must be named after the DLL (`dlls/nvrtc64_130_0`), and
  `UNIXLIB` must be `<module>.so` (`nvrtc64_130_0.so`). The loader derives the Unix
  library name from the DLL path by replacing `.dll` with `.so`; a mismatch makes
  every call return the bridge's NOT_FOUND code while `LoadLibrary` still succeeds.
* A newly added builtin is not resolvable by bare name until the prefix has its
  entry: `wineboot -u` installs it into `C:\windows\system32`. Before that,
  `LoadLibraryA("nvrtc64_130_0.dll")` fails with error 126 while an absolute path
  works - which is a red herring, the DLL itself is fine.
* NVRTC is `cdecl`, not `stdcall`: a `.spec` line `@ stdcall nvrtcX(...)` makes the
  i386 link fail with `undefined reference to nvrtcX@N`.
* `nvrtcSetFlowCallback` takes a *function pointer*, which cannot cross this bridge
  (the SysV host library would call a Win64 callback). It is deliberately not
  exported and the generator reports it, rather than shipping a latent crash.
* `libnvrtc` is in the toolkit lib dir (`/opt/cuda/lib`), which is not on the
  default search path, so the unix side tries the soname first and then the
  toolkit paths.

### Verified (fresh run under wine)
    nvrtc64_130_0.dll loaded at 00006F227CCD0000
    nvrtcVersion -> rc=0 version=13.5
    nvrtcCreateProgram -> rc=0
    nvrtcCompileProgram -> rc=0
    nvrtcGetPTXSize -> rc=0 bytes=723
    nvrtcGetPTX -> rc=0 first line: // Generated by NVIDIA NVVM Compiler
    nvrtcDestroyProgram -> rc=0
    RESULT: PASS

## Where the bogus GPU comes from (corrects an earlier assumption)

The app does **not** enumerate CUDA for its device list. `aiengine.dll` - the module that
logs `ComputeLevel` - imports only `d3d12.dll`, `dxgi.dll`, `DirectML.dll`, `openvino.dll`
and `onnxruntime.dll`; it has no CUDA import at all. Across every binary in the install, the
only importer of `nvcuda.dll` is `tensorrt_rtx_1_5.dll`:

    aiengine.dll imports: d3d12.dll dxgi.dll DirectML.dll zip.dll opencv_world4120.dll
                          libssl-3-x64.dll libcrypto-3-x64.dll CRYPT32 WS2_32 ADVAPI32
                          openvino.dll onnxruntime.dll KERNEL32 MSVCP140 VCRUNTIME140 ...
    nvcuda.dll importers: tensorrt_rtx_1_5.dll   (only)

So `computeLevel:0 / cudaId:-1 / "NVIDIA GeForce GTX 470"` is produced by the D3D12/DirectML
adapter enumeration inside `aiengine.dll`, not by the CUDA driver. The reported VRAM
(11.9404 GB) matches the real card, while the name and CUDA id do not, i.e. the enumeration
half-works: it gets an adapter with a real memory size but no CUDA mapping (hence -1) and
substitutes a default card name. This matters because the TensorRT path that actually runs
models goes through `nvcuda.dll` (now bridged), independently of that list.

## UI: it does render (corrects an earlier conclusion)

An earlier `+win` trace of an early-startup window showed only `SWP_NOZORDER|SWP_NOACTIVATE`
and no `SWP_SHOWWINDOW`, which I read as "the app never shows its window". A later trace of a
run that got further shows the opposite: `dump_winpos_flags flags: SWP_SHOWWINDOW` repeatedly,
and a live run has a *visible* window:

    title            "Video 1 - Default"      (an earlier run showed "Video 1 - Untitled")
    geometry         +0+0, 1458x772, Map State: IsViewable
    capture          evidence/ui-live-*.png
    colours          21088
    entropy          0.30384
    mean (grey)      0.0874

That is real rendered content, not a black square. The earlier all-black captures were of
windows whose client had been killed by my own `timeout` wrappers, so the X window outlived
the process with nothing painting into it.

Two wine stubs show up in this path and are worth recording:

* `dxgi_output_WaitForVBlank` is a stub, called ~6709 times in 45 s by the app's pacing
  thread. It returns immediately instead of waiting for vblank, so that thread spins.
* `NtUserCreateWindowEx` reports `DPI context 0x22 not implemented`; harmless here.

Meanwhile `d3d11_swapchain_Present` / `swapchain_gl_present` / `SwapBuffers` do run, so
D3D11 presentation through wined3d works.

## The inference stack, correctly mapped

The install ships three compute routes, and my earlier notes conflated them:

    aiengine.dll            d3d12.dll, dxgi.dll, DirectML.dll, openvino.dll,
                            onnxruntime.dll            -> device *enumeration*
                            (source of "ComputeLevel", hence the bogus
                             GTX 470 / cudaId:-1)
    tensorrt_rtx_1_5.dll    nvcuda.dll only            -> TensorRT engine path
    neuroserver.exe         Python 3.12 + torch 2.7.0+cu128 + cudart/cublas/
                            cudnn/xformers             -> the diffusion models

`neuroserver.exe` is not a script host: it is the whole PyTorch runtime plus a
headless CLI (`--input-path/--output-path/--filters/--device/--list-gpu/
--upscale-factor/--videoai-metadata`). It also accepts `-c '<python>'`, which
runs code in its own interpreter - that is how I instrumented the stack without
touching the shipped binaries.

    $ neuroserver.exe -c "import torch; print(torch.__version__, torch.cuda.is_available())"
    torch 2.7.0+cu128 False
    $ neuroserver.exe --list-gpu
    WARNING:local_model_service:No GPU devices found

## Why torch cannot see the GPU (root cause, found by tracing the bridge)

> **Resolved in a later session.** torch's GPU path works: `torch.randn(1024, device="cuda")`
> returns real values under Wine. The missing piece was a third driver export table,
> `c693336e-1121-df11-a8c3-68f355d89593`: the CUDA 12 launch path stores device properties at
> worker+8 and its kernel registry at worker+0x28/+0x38 of the block that table's slot 2 hands
> back, so the zero-filled stand-in the bridge served made the registry look empty and every
> launch fell back to `cuKernelGetFunction(host_stub)` -> 400 (`invalid resource handle`).
> Forwarding that table to the host driver, which serves it, fixes the launch path.

torch loads `C:\windows\system32\nvcuda.dll` - my bridge - and PyTorch still
reports no driver. NVCUDA_TRACE showed cudart's actual call sequence:

    nvcuda: cuDriverGetVersion nargs=1 result=0 error=0
    nvcuda: cuInit nargs=1 result=0 error=0
    nvcuda: cuGetExportTable(uuid=6bd5fb6c-5bf4-e74a) nargs=0 result=0 error=0
    cudaGetDeviceCount -> 801   (cudaErrorNotSupported)

Two distinct defects, both fixed or diagnosed:

1. **cuGetProcAddress_v2.** `cuda.h` has `#define cuGetProcAddress
   cuGetProcAddress_v2`, and cudart resolves that spelling by name. My generator
   was emitting a *forwarding* stub for it, so cudart received a host (SysV)
   function pointer and called it from PE code. Before the fix cudart reported
   `cudaErrorInsufficientDriver` (35) with a driver version of 0 even though
   `cuDriverGetVersion` returned 13050 when called directly. Both spellings are
   now hand-implemented in `pe/nvcuda.c` and answer with our own PE thunks:
   cudart then got `cudaDriverGetVersion -> 13050` and `cuInit -> 0` through the
   bridge.

2. **cuGetExportTable.** cudart 12.8 then asks for the export table
   `6bd5fb6c-5bf4-e74a-8987-d93912fd9df9` ("cudart interface") and treats a
   refusal as fatal (801, no further driver call). This is not something the
   bridge can serve by forwarding: the table holds driver-internal function
   pointers, which are SysV addresses PE code cannot call. I tested whether the
   *host* driver serves the same table so its slots could be mirrored:

       $ ./probe/native/exporttable
       cuInit -> 0
       cuGetExportTable -> rc=1 table=(nil)      // CUDA_ERROR_INVALID_VALUE

   It does not - the table is a Windows-cudart-only interface. An independent
   implementation hits the identical wall (the "dark API" table #2, refusing it
   gives the same clean `cudaErrorNotSupported`).

   The clean way round it is to bridge the *runtime* instead of (or as well as)
   the driver: build `cudart64_12.dll` as a wine builtin that forwards to the
   host `libcudart.so` with the same generated-thunk machinery, and force it
   with a `cudart64_12=b` DLL override so torch's bundled NVIDIA DLL is never
   loaded. That sidesteps the export table entirely because the table is only
   used by NVIDIA's own Windows runtime.

## What actually gates an in-app model run: model weights, not the GPU

The 95 installed model descriptors are *descriptors only*. Every backend entry
(`onnx`, `onnx16`, `openvino`, `coreml`, `tensorrt`) names weight files such as
`fnet-fp16-[H]x[W]-[S]x-ml.tz`, and there is not a single `.tz`/`.onnx` file
anywhere under the install or the prefix, nor in `neuroserver/data` (which
`TOPAZ_MODEL_STORE` points at, and which is empty). So weights are fetched per
account on first use, and this prefix is `LoggedOut / Owned: false` with the
app looping on `NetworkRequestManager::handleCheckProductPrice result: 451`.

That is the honest blocker for "one real GPU-accelerated model run end to end":
it needs an authenticated account, not a working GPU stack. The TensorRT route
that the main app uses does not need cudart at all, so it is not blocked by the
export-table issue above.

## cuFFT plan setup: the object-walk export table (resolved 2026-11-29)

`torch.fft.fft2` failed with `CUFFT_INTERNAL_ERROR` after the launch path was fixed. cuFFT
64 (`cufft64_11.dll`) asks for two more driver tables, `21318c60-9714-3248-8ca6-41ff7324c8f2`
(driver context/object table, slot 4) and `6e163fbe-b958-444d-835c-e182aff1991e` (object walk,
slot 7). The bridge now mirrors up to 8 host tables with 128 pre-generated PE thunks per table
(`NVCUDA_FWD_TABLES` / `NVCUDA_FWD_SLOTS` in `nvcuda.h`).

Slot 7 enumerates a module's kernels and calls back into the caller once per node. A Windows
caller hands in a Win64 callback, but the host walk is SysV; forwarding the slot verbatim calls
PE code with the wrong register layout and hangs inside cuFFT's plan setup. The fix is a SysV
adapter (`fft_cb_adapter` in `nvcuda/pe/nvcuda.c`) that re-enters the original Windows callback
with the Win64 ABI.

The subtle part is argument order. The host invokes the callback as `(out, function, node)`:
the second argument is the module's `CUfunction`, the third an internal node key. The Windows
callback stores its second argument (`rdx`) into `*out`, so the adapter must pass the values
through unchanged. Swapping the last two stores the node key instead, and the next
`cuFuncGetAttribute` on it fails with `CUDA_ERROR_INVALID_HANDLE` (400), which cuFFT reports as
`CUFFT_INTERNAL_ERROR`. A genuine `CUfunction` is a plain aligned pointer; the node key is
tagged (unaligned) and is rejected by both `cuFuncGetAttribute` and `cuKernelGetFunction`.

Reproduce with the app's own interpreter:

    $ neuroserver.exe -c "import torch; x=torch.randn(1,3,64,64,device='cuda'); print(torch.fft.fft2(x).abs().mean())"

fp32 FFTs of every shape tested (64x64 and 720x1280, fft2/rfft2/fftn/rfftn) now run on the GPU.
fp16 still follows cuFFT's own power-of-two restriction, not a bridge issue.

## Licensing

Licensing is handled by the vendor installer; this repository ships no licence
material and no account credentials. Model weights are large and are fetched
per model on first use, so a model run is only possible after that download.

## The CLI filter path crashes in OpenCV (open bug)

Driving `ffmpeg.exe -vf tvai_up=model=ahq-12` downloads the model, then dies:

    Unhandled exception: page fault on read access to 0x0000000000000068
      in 64-bit code (0x006ff67805b0d9)
    =>0 0x006ff67805b0d9 in opencv_world4120 (+0x12b0d9)
      1 0x006ff685cb970d in videoai (+0x970d)

The faulting instruction is

    18012b0d0:  cmp %rdx,%rcx
    18012b0d3:  je  0x18012b1cb
    18012b0d9:  mov 0x38(%rdx),%rax     <-- fault

with `rdx = 0x30`, so `videoai` passed **0x30 as a pointer** into an OpenCV
entry point (0x30 + 0x38 = 0x68, exactly the reported fault address). That is a
bad argument, not an OpenCV fault: something upstream handed `videoai` a null or
mis-sized object and it is being passed straight through.

Not caused by the GPU bridge: no cudart/nvcuda/tensorrt module is involved in
that stack, and the same crash reproduces with the weights already on disk.

## The app's real engine, and its argument contract

`neuroserver.exe --input-path ... --output-path ... --filters ...` is rejected:

    INFO:local_model_service:Using device: 0
    ValueError: Invalid arguments for serve mode: filters, output_path, input_path

So it is not a one-shot CLI in that shape; it is a serve loop that validates its
argument groups. `--list-gpu` still reports `No GPU devices found` because that
enumeration goes through torch, which needs cudart (see the export-table item
above). The GUI path does not use cudart.

## Why the GPU had a wrong name (root cause, fixed)

wine's DXGI reported `vendor=10de device=06cd name="NVIDIA GeForce GTX 470"` for an
RTX 5070. The id comes from wined3d's GL backend, which **guesses** the card from
the GL renderer string (`wined3d_guess_card`, `dlls/wined3d/adapter_gl.c:1927`).
That table has no Blackwell entry, so it falls back to a default, which is
`CARD_NVIDIA_GEFORCE_GTX470 = 0x06cd` (`wined3d_private.h:2226`). `dxgi`
publishes `adapter_id.device_id` verbatim (`dlls/dxgi/adapter.c:182`), and the app
derives its display name from that id.

The Vulkan backend does not guess: it uses `VkPhysicalDeviceProperties.deviceID`
(`dlls/wined3d/adapter_vk.c:2208`). Setting the renderer fixes the identity:

    $ WINE_D3D_CONFIG=renderer=vulkan ./dxgiprobe.exe
    adapter 0: vendor=10de device=2f04 vram=12227 MB name=NVIDIA GeForce RTX 5070

and the app then logs `Name: NVIDIA GeForce RTX 5070`. `run-topaz.sh` therefore
sets `WINE_D3D_CONFIG=renderer=vulkan`.

## CUDA ID -1: the LUID, and a bridge fix

With the name fixed the device line still said `ComputeLevel: 0 CUDA ID: -1`.
`aiengine` reaches CUDA through a static cudart (it resolves every `cu*` by
`GetProcAddress` inside one loader, `sub_1800A9750`), and the enumeration called
`cuDeviceGetLuid` - which the Linux driver does not implement:

    nvcuda: cuDeviceGetLuid nargs=3 result=801        # CUDA_ERROR_NOT_SUPPORTED

Without a LUID it cannot match the DXGI adapter to the CUDA device. The bridge now
answers it from DXGI itself (`DXGI_ADAPTER_DESC.AdapterLuid` for the same
ordinal), because wine derives that LUID from `NtAllocateLocallyUniqueId`
(`dlls/win32u/sysparams.c:1814`) - a random value persisted per GPU, not derivable
from PCI. The values now agree exactly:

    bridge: cuDeviceGetLuid(dev=0 luid=00000000000003f5)
    app:    Serial 00000000000003f5

## cudart64_12.dll bridge: built and verified

NVIDIA's Windows cudart needs `cuGetExportTable` (see above), so it can never reach
a device under wine. The bridge replaces the runtime itself, forwarding to host
`libcudart.so`:

    cudart/gen_cudart.py     parses cuda_runtime_api.h -> thunks, spec, ABI header
    cudart/pe/cudart.c       marshalling + hand-written launch thunks
    cudart/unix/cudart_unix.c  dlopen(libcudart.so.13), dlsym, call

    335 entry points parsed, 288 bridged, 47 skipped (by-value Ipc handle structs,
    stream-attribute unions, and the two callbacks)

Verified through wine (probe/cudartprobe.c):

    cudaRuntimeGetVersion -> 0 (13050)
    cudaDriverGetVersion  -> 0 (13050)
    cudaGetDeviceCount    -> 0 (count 1)
    cudaGetDeviceProperties -> 0 (name NVIDIA GeForce RTX 5070)
    cudaMalloc/cudaMemset/cudaDeviceSynchronize/cudaFree -> 0

*Superseded by the CUDA 12.8 regeneration below:* the bridge now reports
`cudaRuntimeGetVersion -> 12080`, because the runtime ABI is generated from the vendored 12.8
headers. The 13050 figures above are from the initial host-toolkit build.

Build facts worth keeping:

* `cuda_runtime_api.h` declares enums as `enum cudaX`, and CUDA's enums live in
  `driver_types.h`; both were needed before the parser stopped calling them
  "struct by value" (that misclassification hid most of the API).
* Default arguments appear as `= 0` *and* as `__dv(0)`; both must be stripped or
  the parameter type text becomes unrecognisable.
* Handle typedefs are pointers, so the generated ABI header declares them as
  `typedef void *cudaStream_t;` - ABI-identical and independent of vendor headers.
* `CUDARTAPI` is `__stdcall` on i386 and empty on x86-64; the runtime is
  `@ stdcall` in the spec (unlike NVRTC, which is cdecl).
* In a `.spec`, `long` is word-sized. 64-bit scalars must say `int64`; using
  `long` produced i386 decorations short by four bytes and the link failed with
  `cudaGraphInstantiate@12` & friends.
* `dxgi`/`dxguid` must be in `IMPORTS` for the LUID query (`IID_IDXGIFactory1`,
  `CreateDXGIFactory1`).

`wineboot -u` installs the new builtin into the prefix (`system32/cudart64_12.dll`).

## What still stands between here and a GPU model run

1. `onnxruntime.dll` in the app has CUDA, TensorRT and DML execution providers.
   The app picks DML, which cannot work under wine (`DmlFusedNode ... non-zero
   status`). It needs a CUDA device from `aiengine`'s own list to choose CUDA.
2. The model path then dies inside `videoai`: it copies a `videoai::Frame` from a
   **null** source (`sub_180006710` -> `mov 0x38(%rdx)` with `rdx = 0 + 0x30`), so
   `opencv_world4120+0x12b0d9` faults at `0x68`. The null is field `+632` of the
   pipeline object, i.e. an upstream stage produced no frame. This is the open bug.
3. `neuroserver` (torch) still reports `No GPU devices found`, because torch loads
   its own NVIDIA cudart by absolute path (`torch/lib/cudart64_12.dll`), which a
   DLL override cannot redirect; the runtime bridge would have to be installed in
   its place (rename/copy) to help that consumer.

`run-topaz.sh` now honours an explicit `WINEDEBUG` (`${WINEDEBUG:--all}`) so traces
can be taken without editing the launcher.

## Startup hang is state-dependent (open lead)

Across runs the app either shows a real UI or hangs with every window created but
unmapped, and the one observable difference is which document it opened:

    title "Video 1 - Default"  -> window IsViewable, 1458x772, 21088 colours
                                  (artifact evidence/ui-live-*.png)
    title "Video 1 - Untitled" -> all windows IsUnMapped, main-thread log frozen
                                  right after the QML warnings

The Default project does exist
(`Documents/Topaz Video Projects/Default/project.tvai`) and `allProjects` lists it,
so the Untitled case means the project was not opened. Settings are not in
HKCU\Software (no Topaz key) and not in a file under AppData, so the store still
has to be located; `alwaysShowStartupPresetDialog` defaults to true, and a startup
preset dialog that never maps would leave the main window created-but-unmapped
exactly as observed.

Both renderers were tested: the hang reproduces with the default GL path and with
`WINE_D3D_CONFIG=renderer=vulkan`, so this is not a wined3d backend problem.

## The model-run crash is upstream of every GPU backend

Evidence (identical on all three device selections, so it cannot be a backend
choice or a bridge problem):

    tvai_up=model=ahq-12:device=0    exit=5  out=44 B  crash=1
    tvai_up=model=ahq-12:device=-1   exit=5  out=44 B  crash=1     (CPU)
    tvai_up=model=ahq-12:device=-2   exit=5  out=44 B  crash=1     (auto)

`device=-1` is CPU, and it still faults, so the DirectML/CUDA/TensorRT question is
downstream of this bug: no backend is ever reached, and the run never loads
`DirectML.dll` or `cudart64_12.dll` at all. What the run *does* do is drive the
nvcuda bridge for 126 calls - `cuInit`, `cuDriverGetVersion`, 111 x
`cuDeviceGetAttribute`, `cuModuleGetLoadingMode`, three `cuGetExportTable` - i.e.
enumeration only, then the fault.

### The exact fault

`videoai.dll` copy-constructs a `Frame` from a null pointer:

    sub_180006710   Frame::Frame(Frame const&)      rva 0x6710
        -> sub_1800096F0(this, src)                 rva 0x96f0
             -> cv::Mat::operator=(this+48, src+48)

with `src == 0` the argument becomes `0x30`, and OpenCV reads `0x30+0x38 = 0x68`
(`opencv_world4120+0x12b0d9`). `sub_1800096F0` has **no null check**; the vendor
code assumes a valid source frame.

### Who is supposed to fill that slot

    sub_180085A30   stage::pushFrame(this, shared_ptr<Frame> const* in)  rva 0x85a30

    if ( *(this+625) == 0 ) return 0;                       // stage disabled -> drop
    if ( *(this+629) == 0 ) {                               // once per run
        auth = AuthManager::__pAuthManager (or ReloadInstance());
        TopazAuthManager = _RTDynamicCast(auth, ...);
        if ( TopazAuthManager && sub_1800AA4E0() == 0 ) {
            log(" INFO: Failed enterprise check");
            return 0;                                       // drop
        }
        *(this+629) = 1;
    }
    if ( *(this+627) != 0 ) {                               // flush path
        copy = new Frame(0xC0, *in);  refcount++;
        (**(this))(this, &copy);        // emit downstream
        *(this+632) = copy;  *(this+640) = refcount;        // <-- the slot
    } else {                                                // normal path
        queue.push_back(*in);
        if ( queue.size() == *(this+608) ) { sub_180070310(this); *(this+627)=1; sub_180085100(this); }
    }
    return 1;

and the consumer that faults is

    sub_180066920   rva 0x66920
        v = operator new(0xC0);
        sub_180006710(v, *(_QWORD *)(*a1 + 632));           // null when nothing was flushed
        ... *(_DWORD *)(*(_QWORD *)(*a1 + 632) + 144LL) ... // +144 read too

So the crash means `+632` was never assigned: either `+625 == 0` (silent drop) or
the enterprise check returned 0 (logged drop) or the queue never filled. All three
are vendor-side gating, none is a wine/CUDA defect.

### The enterprise gate is a network call

    sub_1800AA4E0   rva 0xaa4e0   (called from the frame path above)

    1. if ( sub_1800AF9E0() == 0 ) return 1;            // not an enterprise build -> allow
    2. env "TVAI_DEVELOPER_MODE" == "1" -> staging
    3. GET https://api.topaz-labs.net/v3/enterprise/heartbeat
       headers: x-api-key, client id 52142a17-014e-42f0-8e6c-de1b0edcb0a3
                (staging id "staging-52142a17-...")
    4. return ( http_status == 200 );

and `videoai` also consults `TVAI_TRIAL_ALLOWED` (rva 0x6bc83, in `sub_18006B6C0`)
plus a virtual `AuthManager` call that returns a float state. This is the
same auth surface that logs `[TopazAuthManager]parseAuth got detailsnull` in every
wine run, and the price endpoint that returns 451 through our egress.

Setting `TVAI_TRIAL_ALLOWED=1` does **not** change the crash, so that particular
flag is not the gate that drops the frame; the remaining candidates are `+625`
(stage enabled) and the heartbeat status, and neither can be observed without a
debugger (`ptrace_scope=1` blocks attach, even to descendants).

### What a debugger would have shown

With `ptrace` available the single useful breakpoint is `sub_180085A30` entry and
return: the return value (0 vs 1) plus `*(this+625)`/`*(this+627)`/`*(this+632)`
after the call settle which of the three drop paths is taken. Without it the next
step must be inference from the vendor log, which is why the `+625` flag's writer
(`sub_180064230`, five references to 0x271) is the next thing to read.

## Torch cannot borrow the cudart bridge

Replacing `neuroserver/Lib/site-packages/torch/lib/cudart64_12.dll` (573,952 B,
NVIDIA's) with the bridge (430,107 B) makes `import torch` **hang** with no output
at all (exit 124 at 240 s, 0 log lines), and `import torch;print('ok')` exits 0
without printing. The NVIDIA DLL was restored byte-for-byte afterwards
(`573952` bytes). A bridge for torch cannot be a drop-in swap: torch is built for
CUDA 12.x while the bridge is generated from CUDA 13 headers, and `cudaDeviceProp`
and friends are passed by pointer and filled on the host, so layout drift is a real
hazard, not a theoretical one.

## The null frame: exact chain from the wine backtrace

wine prints a backtrace for the unhandled exception, and it names every frame
(`/tmp/tvai8.log`):

    Backtrace:
    =>0 opencv_world4120+0x12b0d9   movq 0x38(%rdx), %rax     (rdx = 0x30)
      1 videoai+0x970d                                         sub_1800096F0
      2 videoai+0x679c                                         sub_180006710  Frame copy ctor
      3 videoai+0x66bdc                                        sub_180066920  worker body
      4 videoai+0x59c7e                                        thread proc
      5 _beginthreadex_trampoline  dlls/msvcrt/thread.c:202
    register dump: rdx=0000000000000030 rdi=0000000000000030 r12/r13/r14=0

so the copy is the **worker's own prologue**, not the flush path:

    sub_180066920(stage **a1)                      rva 0x66920
        stage = *a1;
        if ( *(stage + 596) == 0 ) return;         // work count
        do {
            if ( *(stage + 625) == 0 ) break;      // stage enabled
            v = operator new(0xC0);
            Frame::Frame(v, *(Frame **)(*a1 + 632));   // <-- copies stage->frame
            ... emit downstream ...
        } while (...);

and `stage+632` is written **only** in the flush branch of the producer:

    sub_180085A30   rva 0x85a30
        if ( *(this+625) == 0 ) return 0;
        if ( *(this+629) == 0 ) { enterprise check; *(this+629) = 1; }
        if ( *(this+627) != 0 ) { ... *(this+632) = copy; *(this+640) = refcount; }   // sets it
        else { queue.push_back(*in); if (queue.size() == *(this+608)) { ...; *(this+627) = 1; ... } }

`sub_180081A40` (stage init) sets `*(stage+625) = 1` unconditionally and
`*(stage+627) = (*(stage+104) != 0)`, so the enabled flag is not the gate; the
stage's frame slot is simply read by a worker thread that runs before any producer
assigned it.

### What this means

The crash is an **ordering/state defect inside the vendor pipeline**: a worker
consumes `stage+632` with no null check and no synchronisation that would
guarantee a producer ran first. It is independent of GPU, backend and bridge,
which is why `device=0`, `-1` (CPU) and `-2` (auto) all fault at the same
instruction with the same registers, and why `cudart64_12.dll` and `DirectML.dll`
are never even loaded in that run.

Consequences for this project:

* No bridge defect is involved. All bridge evidence stands on its own (device
  enumeration, 1024/1024 element compute, nvrtc PTX, LUID match).
* A model run through the *ffmpeg/tvai CLI* cannot be completed without either
  fixing the ordering in vendor code (out of scope: patching the app binary) or
  finding a calling convention that makes the vendor order the stages itself -
  which is what the GUI does, and is the reason the next attempt is a GUI job
  rather than more CLI work.
* Recording it as a blocker is honest: on this evidence the CLI path is broken
  for reasons that predate wine.

## The app's settings store is the HKCU registry key

Earlier searches for a config file came up empty because Qt uses QSettings on Windows,
i.e. the registry:

    HKCU\Software\Topaz Labs LLC\Topaz Video

Values seen there (a `reg query /s` dump): `allProjects`, `alwaysShowStartupPresetDialog`
(true), `appWindowVisibility` (0x2), `appWindowPosX/Y` (4,0), `appWindowWidth/Height`
(0x5aa x 0x300 = 1450x768 - the same 1458x772 the one rendering run produced),
`appScreenName` (`\\.\DISPLAY1`), plus the big `*Raw` JSON blobs (`audioCodecListRaw`,
`exportEncoderListRaw`, `gpuList`, ...) that the app logs at startup.

Manipulating two of them (`alwaysShowStartupPresetDialog=false`,
`appWindowVisibility=1`) does **not** make the window appear, so the visibility flag is not
the show gate. Note the app rewrites this key on exit and left only those two values
behind after a run, so it does not round-trip the whole dump.

## What the window trace actually shows

`WINEDEBUG=+win` on a startup, filtered to window positioning:

    hwnd 0x8008e  NtUserCreateWindowEx  cs 1196,590 168x194   <- the document window
    hwnd 0x8008e  set_window_text      L"Video 1 - Untitled"
    hwnd 0x8008e  calc_winpos ... swp 0,0 0x0 flags 00001837 style 86cf0000
    dump_winpos_flags flags: SWP_SHOWWINDOW     <- belongs to other hwnds, not 0x8008e

`flags 0x1837` = NOSIZE|NOMOVE|NOZORDER|NOACTIVATE|FRAMECHANGED|NOOWNERZORDER **without**
`SWP_SHOWWINDOW`, and the window style `0x86cf0000` has no `WS_VISIBLE` bit. There is **no
`NtUserShowWindow` call anywhere** in the trace. Only these hwnds ever get
`SWP_SHOWWINDOW`: `0x10020` (crashpad `Message` window), `0x10080`, `0x20082`, `0x3009c`,
`0x3009e` - Qt's hidden message/surface windows, not the UI.

That is why forcing a map paints pure black: wine never told the client the window became
visible, so Qt never gets an expose and never renders a frame
(`import -window` measured `colours=1 entropy=0 mean=0`). A manually mapped window is
therefore not a valid test of the renderer, and the earlier "black after map" observation
says nothing about the RHI backend.

The app is nevertheless alive and idle in its event loop (`+sync` shows the main thread in
`NtWaitForMultipleObjects` on two handles with an infinite timeout), and its log stops at
292 lines right after `ExportFilterView.qml:218 Connections` in every run.

## Two UIs / black squares were dead-client windows

At one point `xwininfo` reported **99** windows matching `topaz video.exe` while no live
app process existed: every killed instance (they were killed by `pkill`/`timeout`, which
tears the client down mid-call) leaves its window tree behind, and those windows are
unmapped but still in the X tree. None are `IsViewable`, so they do not paint - but a
partially-mapped one from a live-but-hung instance is exactly the "black square" the
operator saw, and two such instances are the "2 UIs". Cleanup that actually helps:
`wineserver -k`, then `xdotool windowunmap` any survivor; never leave a run unterminated.

## The app's GPU list comes from D3D12/DirectML, not CUDA

`fetchGPUInfo` (aiengine.dll, rva 0x1e0d0) builds the list the UI shows, and the log line
for a device carries `DataType: 1`, `ComputeLevel: 0`, `CUDA ID: -1`. Meanwhile the same
process drives the nvcuda bridge for a full, successful enumeration:

    cuInit, cuDriverGetVersion, cuDeviceGetCount, cuDeviceGet,
    cuDeviceGetName, cuDeviceTotalMem, 111 x cuDeviceGetAttribute,
    cuDeviceGetUuid, cuDeviceGetLuid            (every one result=0)

so the CUDA device is present and healthy; the *list* simply is not built from it. That is
the concrete meaning of "we don't want DirectML": `aiengine` has to enumerate through CUDA
for `computeLevel`/`cudaId` to be filled, and no env var or string in `aiengine.dll`
(`TVAI_*`, `*_DML*`) selects that today.

## Bridge attributes now provably equal the host driver

New probes: `probe/attrdump.c` (guest) and `probe/native/attrdump.c` (host control), both
built from the same source. Guest output through wine matches the host field for field:

    attr 0x4b COMPUTE_CAPABILITY_MAJOR  12      (host 12)
    attr 0x4c COMPUTE_CAPABILITY_MINOR  0       (host 0)
    attr 0x6f PCI_BUS_ID                1024    (host 1024)
    attr 0x70 PCI_DEVICE_ID             1       (host 1)
    attr 0x76 IS_MULTI_GPU_BOARD        100     (host 100)
    attr 0x84 COMPUTE_PREEMPTION_SUPPORTED 0    (host 0)

The one intentional difference is `cuDeviceGetLuid`: the host driver returns 801
(NOT_SUPPORTED) and no LUID, the bridge returns 0 with the DXGI adapter LUID
(`00000000000003f5`) and `nodeMask=1`.

## The cudart interface table (CTM) is what made CUDA unusable

`cuGetExportTable` was served with 256 identical stubs. That is wrong in a way that is
invisible until you read the caller: the table for the cudart interface UUID
(`6bd5fb6c-5bf4-e74a-8987-d93912fd9df9`) is **not an array of interchangeable slots**, it is a
mixed struct whose word 0 is an interface version and whose fixed offsets are functions.
`aiengine` validates it before it will use the driver at all (`sub_1800B5620`, rva 0xb5620):

    mov  rax, [rdi+98h]              ; the CTM table
    cmp  qword ptr [rax], 30h        ; table[0] = interface version, must be > 0x30
    jbe  fail
    lea  rcx, [rdi+0A8h]             ; out
    lea  rdx, [rdi+0C0h]             ; out2
    call qword ptr [rax+10h]         ; +0x10 = version query
    cmp  qword ptr [rdi+0C0h], 1E7h  ; result must be >= 487
    jb   fail
    ...
    call qword ptr [rax+30h]         ; +0x30 = another version query, needs >= 14

with `fail` returning 35, i.e. `CUDA_ERROR_INSUFFICIENT_DRIVER`. A stub that returns success
but writes nothing leaves both outputs zero, so every check fails, the runtime declares the
driver insufficient, and the app falls back to DirectML - the "CUDA ID: -1 / ComputeLevel: 0"
line. This is also the `cudaGetDeviceCount rc=35` seen from the static runtime earlier.

The bridge now serves a real CTM for that UUID (`ctm_table` in `pe/nvcuda.c`):

* word 0 = **13050**, the version of the runtime the bridge actually forwards to
  (`libcudart.so.13`, CUDA 13.5) - not an invented constant;
* `+0x10` and `+0x30` = `ctm_report_version`, which writes that version into whichever of its
  argument slots is a writable 8-byte output (checked with `VirtualQuery`, because the two call
  sites pass an output pointer and, in the nested-table case, a u32 request);
* other entries keep the logging stub.

Observed through `NVCUDA_TRACE=1`:

    nvcuda: cuGetExportTable(served-ctm)
    nvcuda: ctm_report_version(out=00000074519E0BE8 out2=0000000000000000) -> 13050

so the version gate is satisfied now.

## Two separate device identities, and a stale one is persisted

The app logs two different things and they disagree:

    INFO: 0 Device Id: 0 Name: NVIDIA GeForce RTX 5070 ... Serial ...0003f5   <- live enumeration
    "gpuList": [...,{"index":0,"name":"NVIDIA GeForce GTX 470"}]              <- HKCU setting

`gpuList` is a **persisted setting** (`HKCU\Software\Topaz Labs LLC\Topaz Video`), written on
an earlier run when wine's GL renderer still reported device `0x06cd`. The UI reads the setting,
so the wrong name can survive a correct fix until that value is refreshed. `fetchGPUInfo`
(rva 0x1e0d0) is also *not* where `cudaId` comes from: its only graphics calls are
`CreateDXGIFactory1` and `d3d12_101` (`D3D12CreateDevice`), and it never touches CUDA - the
`DeviceInfo+128` (CUDA ID), `+132` (ComputeLevel) and `+136` (DataType) fields it leaves at
`-1 / 0 / 1` are filled by whoever builds the list, not by the enumerator.

## Session 3: the export-table contract, the cudart ABI, and the window show gate

### `cuGetExportTable` serves two different interface UUIDs

With `NVCUDA_TRACE=1` a single torch initialisation asks for two tables:

```
nvcuda: cuGetExportTable(uuid=6bd5fb6c-5bf4-e74a) ... cuGetExportTable(served-ctm)
nvcuda: cuGetExportTable(uuid=a094798c-2e74-2e74) ... cuGetExportTable(served-stub-slots)
```

The first is the cudart interface table ("CTM") that `aiengine` validates at `sub_1800B5620`
(`table[0] > 0x30`, `call [rax+10h]` result `>= 0x1E7`, `call [rax+30h]` `>= 0xE`). The second
UUID is a different table entirely, and it is the one whose slots the consumer actually calls:

```
nvcuda: export_call(a=0x...998 b=0x...9b0) from torch_cuda.dll+0x421dced A=<16 zero bytes> B=<...0101>
nvcuda: cuDevicePrimaryCtxGetState nargs=3 result=0   (x3)
RuntimeError: CUDA error: CUDA driver version is insufficient for CUDA runtime version
```

A shared stub cannot say which slot was used, so every CTM word now has its own trampoline
(`ctm_slot_N` -> `ctm_dispatch(index, a..f)`), each logging `idx=` plus its six arguments. Unknown
slots return `CUDA_ERROR_NOT_SUPPORTED` - deliberately not `CUDA_SUCCESS`, because a slot that
claims success without writing its out-parameter makes the consumer read zero and report
"driver version insufficient" (35), which is exactly the failure being chased.

**Where this stops.** `torch_cuda.dll` imports no cudart at all (`llvm-readobj --coff-imports`:
c10_cuda, cusparse64_12, cufft64_11, cusolver64_11, cudnn64_9, cublas64_12, cublasLt64_12,
torch_cpu, c10, KERNEL32, MSVCP140, VCRUNTIME140) - its CUDA runtime is statically linked inside
it. That runtime only reaches the driver through these undocumented tables, and NVIDIA's own
`cudart64_12.dll` does the same: placed next to a probe it returns `cudaGetDeviceCount -> 35`
**without calling a single slot**, i.e. it rejects the table on a field value we cannot derive
(the layout of the `6bd5fb6c` / `a094798c` tables is not published in any header - `cuda.h` only
declares `cuGetExportTable`). This is the honest blocker for routing torch's GPU work through
the bridge; our own `cudart64_12.dll` avoids it completely because it forwards by symbol name
instead of through the table.

### The cudart bridge must be generated from CUDA 12.8, not from the host toolkit

CUDA 13's `driver_types.h` **removed and reordered** `cudaDeviceProp` fields. Comparing the two
headers field-by-field:

```
12.8 field count: 94   13.5: 93    12.8 is exact prefix of 13.5: False
first divergent index 12: 12.8=clockRate 13.5=totalConstMem
absent in 13.5: clockRate, deviceOverlap, kernelExecTimeoutEnabled, computeMode,
                maxTexture1DLinear, memoryClockRate, singleToDoublePrecisionPerfRatio,
                cooperativeMultiDeviceLaunch
added in 13.5:  deviceNumaConfig, deviceNumaId, mpsEnabled, hostNumaId, gpuPciDeviceID,
                gpuPciDeviceSubsystemID, hostNumaMultinodeIpcSupported
```

A bridge generated from 13.x headers therefore hands a 12.x caller a struct whose fields sit at
different offsets - memory corruption, not a clean error. The fix is structural: `cudart/sdk12/`
vendors the CUDA 12.8 headers (refreshed by `cudart/fetch_sdk12.sh` from the versioned
`nvidia-cuda-runtime-cu12==12.8.90` wheel) and the unix side dlopens the matching
`libcudart.so.12`, so the thunk ABI matches by construction rather than by luck.

The generator also only matched functions returning `cudaError_t`, which silently dropped every
pointer-returning entry point - including `cudaGetErrorString`/`cudaGetErrorName`, whose absence
wine reported as `Call ... to unimplemented function cudart64_12.dll.cudaGetErrorString`. It now
matches `extern ... CUDARTAPI name(...)` for any return type, classifies pointer results
(9 of them) and emits them as pointer-sized. Coverage of the parsed prototypes went 288 -> 291
of 338; the shipped `cudart64_12.spec` exports 288 unique names, and the DLL's export table
matches the spec.

Verified through wine in a minimal process (`probe/cudartprobe.exe`):

```
cudaRuntimeGetVersion -> 0 (12080)
cudaGetDeviceCount    -> 0 (count 1)
cudaGetDeviceProperties -> 0 (name NVIDIA GeForce RTX 5070)
```

and the same runtime natively (`python3 -c` on the very same `libcudart.so.12`) gives
`driver 13050 / runtime 12080 / count 1`, so the bridge is not inventing anything.

### The app creates its document window and never shows it - wine is not at fault

A control probe (`probe/windowtest.c`) creates an ordinary `WS_OVERLAPPEDWINDOW` and repaints a
moving bar from a 30 ms timer. In this exact session:

```
hwnd=000000000001005A visible=1
frames=66  frames=133  frames=200  frames=267  frames=334     (~33 fps)
two screenshots 3 s apart: 444 pixels changed (0.19%), colours=3, entropy=0.175
```

So wine shows, paints and animates windows here. The application, meanwhile, creates its windows
and never passes them to `ShowWindow` - `WINEDEBUG=+win` shows the creation and the positioning,
but no `show_window` for them at all:

```
NtUserCreateWindowEx hwnd 0x1005a cs 0,0 1920x1080 ...
NtUserCreateWindowEx hwnd 0x1005e cs 0,0 1920x1080 ...
NtUserMoveWindow 0x10084 -1171,718 1544x898 1
show_window hwnd=0x10080, cmd=5 ... (only Qt helper surfaces, created as 0x0)
```

`QT_OPENGL=software QT_QUICK_BACKEND=opengl` (the app ships `opengl32sw.dll`) changes nothing, and
neither does passing a media file on the command line: every run stops after the same 292 log
lines. Opening the file argument does not reach a different code path - the log ends at
`qrc:/filters/views/export/ExportFilterView.qml:218` in both cases.

The show decision therefore lives in the app's compiled QML. `tools/extract_rcc.py` locates the
resource name section (`u16 length`, `u32 hash`, UTF-16BE chars; 223 names starting at
`0x11cf070`, e.g. `ExrImportDialog.qml`, `TPreviewPane.qml`) but the container header is not where
the documented RCC layout puts it, so the payloads are not extracted yet. A cross-process
`ShowWindow` helper (`probe/showhelper.c`) was written to test whether the window would render if
shown, but `EnumWindows` hangs inside wine for that helper, so that experiment is inconclusive.

### Leftover wine services are what produce "black squares" and a second UI

`wineserver -k` does not reap the per-prefix service processes; they accumulate and keep their X
windows and CUDA contexts alive. A census by `WINEPREFIX` found 30 orphans for this prefix, the
oldest 5 h 50 m old (`services.exe`, `winedevice.exe`, `explorer.exe`, `plugplay.exe`, `rpcss.exe`,
`svchost.exe`). They are the source of the duplicate window sets: 19 to 22 hidden
`Video 1 - Untitled` / `Topaz Video` windows from earlier instances existed simultaneously.

Hygiene that works, and that `run-topaz.sh --stop` should grow:

```
for pid in $(ps -eo pid,comm | awk '$2 ~ /^(services|winedevice|explorer|plugplay|rpcss|svchost)\.exe$/ {print $1}'); do
    pre=$(tr '\0' '\n' < /proc/$pid/environ | sed -n 's/^WINEPREFIX=//p' | head -1)
    [ "$pre" = "$PREFIX" ] && kill -9 "$pid"
done
```

Killing them mid-flight can also wedge the prefix (new `wine` processes then hang with zero
output, even under `WINEDEBUG=+process,+server`); removing `/tmp/.wine-$(id -u)/server-*` and
re-running `wine cmd /c echo ok` restores it.

### Export matrix of the bundled ffmpeg 8.1 (`--toolchain=msvc`, ffprobe-verified)

Run under wine on the prefix's own `ffmpeg.exe`/`ffprobe.exe`, source `probe.mp4` (640x360, 24 fps):

| target | command | result | ffprobe |
| --- | --- | --- | --- |
| FFV1 lossless | `-c:v ffv1 -level 3 -g 1 out.mkv` | **works**, 1 920 583 B | `ffv1`, yuv420p, 640x360, 24/1 |
| ProRes 4444 | `-c:v prores_ks -profile:v 4444 -pix_fmt yuv444p10le out.mov` | **works**, 8 363 515 B | `prores` profile 4444, yuv444p12le, 72 frames |
| ProRes Proxy | `-c:v prores_ks -profile:v proxy -pix_fmt yuv422p10le out.mov` | **works**, 1 676 493 B | `prores` profile Proxy, yuv422p10le, 72 frames |
| EXR linear, float | `-pix_fmt gbrpf32le -c:v exr` | **works**, 2 770 952 B/frame | `exr`, gbrpf32le, `color_transfer=linear`; EXR chlist pixel type `0x02` = FLOAT |
| EXR linear, half | `oiiotool lin_001.exr -d half -o half_001.exr` | **works**, 1 388 673 B (= half the float size) | oiiotool: `640 x 360, 3 channel, half openexr` |
| EXR log-encoded | `-vf zscale=t=log100` / `lutrgb` | **fails** | encoder returns EINVAL; zscale alone fails to PNG too |
| H.264 / HEVC | `h264_mf`, `hevc_mf`, `h264_nvenc`, `hevc_nvenc` | **fails in the base build** | see below; NVENC resolved by the codec modules |

The ffmpeg in this install has **no software H.264/HEVC encoder at all**: `-encoders` lists only
`libvpx`/`libvpx-vp9` plus hardware wrappers (`h264_mf`, `hevc_mf`, `h264_amf`, `hevc_amf`,
`h264_qsv`, `h264_nvenc`, `hevc_nvenc`, `h264_d3d12va`, `hevc_d3d12va`). Each hardware path fails
under wine: `h264_mf` returns "Generic error in an external library", `hevc_mf` and both `_nvenc`
return EINVAL because NVENC goes through `NvEncodeAPICreateInstance`, which our `nvcuda` bridge does
not export (the bridge serves the CUDA driver API from `cuda.h`; NVENC is a separate interface in
`libnvidia-encode.so.1` with its own function-list struct).

**Resolved 2026-11-28.** `nvcuda` still does not export the codec APIs, and does not need to:
the `nvencodeapi64/` and `nvcuvid/` winelib modules in this repository dlopen
`libnvidia-encode.so.1` and `libnvcuvid.so.1` directly. With them `h264_nvenc`, `hevc_nvenc`
and `av1_nvenc` encode, `av1_cuvid` decodes bit-exactly against libdav1d, and the app's UI
exports Starlight in all three codecs. Verification is in `NOTES.md` "Hardware decode and
encode" and `docs/preview-av1-decode.md`.

`-hwaccels` in this build: `cuda dxva2 qsv d3d11va d3d12va amf`. **There is no Vulkan compute
acceleration path in the shipped ffmpeg**, so "prefer Vulkan compute" cannot be satisfied by it;
the only GPU compute route in this app is CUDA/TensorRT through the bridge.

`zscale` (libzimg) is broken under wine independently of the encoder: `-vf zscale=t=log100` fails
with EINVAL even when writing PNG, which is why the log-HDR image path cannot use it.

### The window show gate is in the vendor QML - and the patch that fixes QML still does not map it

The QML sources are readable: `tools/extract_qml.py` inflates the resource streams (197 QML payloads
from `Topaz Video.exe`), and the exact section bases come from the binary's own startup code -
`qRegisterResourceData(version, tree, names, data)` is called once per blob with those addresses in
`rdx`, `r8`, `r9` (found through the Qt6Core import; the argument order is `r8`=names, `r9`=data,
`rdx`=tree - verified by reading a names section that starts with `00 07 03 80 48 90 "mainapp"`).
The scan is now automated: `tools/rcc_scan.py` finds these call sites, validates the tree and
scores candidates by QML anchors, and both repack tools use it by default.

`TMainApp.qml` shows why windows stay hidden, and it exists in two copies (`qrc:/TMainApp.qml` - the
one the engine loads, warned about as `qrc:/TMainApp.qml:762` - and the `mainapp/` module copy):

```qml
ApplicationWindow {
    id: mainApp
    visible: false
    ...
    Component.onCompleted: {
        windowAgent.setup(mainApp);                       // QWindowKit frameless agent
        ...
        mainSettings.restoreWindow();
        // mainApp.visible = true;                        // commented out by the vendor
        if (constants.app.isMac && ...) mainApp.showFullScreen();
        else mainApp.visibility = mainSettings.appWindowVisibility;
    }
}
```

`patches/qml-force-visible.py` rewrites that to `visible: true` in both copies, in place, and
neutralises the two QWindowKit calls (`windowAgent.setup`, `titleBarWin.register`) into `void 0;`.
It verifies the result by re-reading the file: `verified: 2 stream(s) on disk contain 'visible: true'`.

**It does not make the window visible.** The measurements that localise the problem:

```
+win trace, patched:   show_window hwnd=0x10080, cmd=5 ...  (only 0x0 Qt helper surfaces)
                       no show_window for any top-level window
appWindowVisibility=5: a window is resized to 1914x1048 - the QML assignment DOES reach Qt
                       (real fullscreen geometry), and is still never mapped
--no-windowagent:      unchanged
probe/windowtest.exe:  visible=1, frames 66->334, two screenshots 3 s apart differ by 444 px
```

So Qt creates, sizes and lays out its windows, the QML visibility request reaches Qt, wine can
obviously show and animate windows in this session - and the top-level still never reaches
`ShowWindow`. That puts the suppression in the QPA show path (`QWindowsWindow::setVisible`), not in
QML, and the next step is to instrument that path (IAT hook on the Qt6Gui entry point, or a wine-side
trace of the window operations) instead of patching more QML.

The install is left pristine: `patches/qml-force-visible.py --revert` restores the `.topazorig`
backup, and the file's md5 matches the original (`f4e89d1e1bd537631e8cc3873b9a5aeb`, 72 408 656 bytes).

#### Correction: the shipped binary runs precompiled QML, so editing the resource text does nothing

Three tests settle this, and they invalidate the earlier "the handler aborts" reading:

| test | result |
| --- | --- |
| `title: "PATCHED-LIVE-CHECK"` written into both `TMainApp.qml` copies (same byte length, in place, verified on disk) | no window ever carries that title |
| property broken on purpose: `constants.app.windowTitlX` | **no diagnostic** - a live source would log `Cannot read property 'windowTitlX' of undefined` |
| the app's own diagnostic for that file | `qrc:/TMainApp.qml:762:5: QML DropArea: Cannot anchor ...`, and line 762 of the extracted source is that DropArea |

The line numbers match, so the resource really is the source of that file - but changing it has no
effect, which means `Topaz Video.exe` executes qmlcachegen **bytecode**, with the source kept for
tooling and diagnostics. Any attempt to change window behaviour has to patch the compiled unit or the
QPA show path, not the QML text.

Scope: this applies to `/mainapp/TMainApp.qml`, which is AOT-compiled. The units repacked by
patches 0005/0006 (`/startup/MainPage.qml`, the videomanager pages and
`/workflows/TFFBenchmarkDlg.qml`) are compiled from registered source on first run, so their edited
text does take effect once the stale `.qmlc` cache entries are removed (SETUP 6.3).

Retraction: the claim that `Component.onCompleted` aborts before the show call was based on the
absence of `console.info("TVAI_MODEL_DIR, veaiDataFolder")` from the log. The app's log captures no
QML console output at all (`grep -c "qml: "` is 0), so that absence proves nothing.

State of the install: pristine. `patches/qml-force-visible.py --revert` restored the
`.topazorig` backup and the md5 matches the original (`f4e89d1e1bd537631e8cc3873b9a5aeb`).
