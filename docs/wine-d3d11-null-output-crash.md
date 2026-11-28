# Wine bug report: d3d11 resource creation crashes on a NULL output pointer

Ready-to-file WineHQ Bugzilla report for `d3d11_device_CreateTexture2D`
dereferencing `ppTexture`, with the self-checking test program, both observed
outputs, the root cause and the patch used in this repository
(`patches/0003-d3d11-null-output-resource-creation.patch`).

Everything below is written against **stock Wine sources at
`c9afae1540f7a0a59600862bacc76e1825455391` (wine-11.22)**: the crash was
reproduced with a `d3d11.dll` built from an unmodified
`dlls/d3d11/device.c` and run in a freshly created, empty prefix.

## Bugzilla fields

| field | value |
| --- | --- |
| Product | Wine |
| Component | d3d |
| Summary | d3d11: CreateTexture2D and the other resource-creation methods crash on a NULL output pointer instead of returning S_FALSE |
| Version | wine-11.22 (git c9afae1540f7a0a59600862bacc76e1825455391) |
| Severity | Normal |
| Hardware | x86-64 |
| OS | Linux |
| Distribution | Arch Linux (CachyOS kernel 7.3.6-1-cachyos), NVIDIA GPU `10de:2f04`, Vulkan wined3d renderer |

## Description (comment text)

D3D11 documents that the resource-creation methods accept a NULL output
pointer to validate the description and, if the description is valid, return
`S_FALSE` without creating anything:

> `[out, optional] ppTexture2D` — A pointer to a buffer that receives a
> pointer to a `ID3D11Texture2D` interface for the created texture. Set this
> parameter to NULL to validate the other input parameters (the method will
> return S_FALSE if the other input parameters pass validation).
> — <https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11device-createtexture2d>

The same sentence is in the documentation for `CreateBuffer`
("S_FALSE indicates a pass"), `CreateTexture1D` and `CreateTexture3D`.

Wine creates the resource and then unconditionally writes the interface
pointer through the caller's output pointer. With that pointer NULL the write
faults, so any application that uses the documented validation call crashes.
`dlls/d3d11/device.c` at the reported commit:

| method | function starts | dereference |
| --- | --- | --- |
| `CreateBuffer` | 4068 | 4080 |
| `CreateTexture1D` | 4085 | 4097 |
| `CreateTexture2D` | 4102 | **4114** (mpv reaches this one first) |
| `CreateTexture3D` | 4119 | 4131 |

## Steps to reproduce

Build the attached `d3d11_null_output_test.c` (also in this repository at
`probe/d3d11_null_output_test.c`):

```bash
x86_64-w64-mingw32-gcc -O1 -o d3d11_null_output_test.exe \
    d3d11_null_output_test.c -ld3d11
WINEPREFIX=/tmp/wine-d3d11-test wine d3d11_null_output_test.exe
```

The prefix is empty apart from `wineboot -i`; no DLL overrides, no native
DLLs, no wrapper. The program checks both sides of the contract: NULL output
must return `S_FALSE`, and a real output pointer must still return `S_OK` and
yield an object.

## Expected behaviour

```
D3D11CreateDevice            hr=0000000000 expected=0000000000 PASS
CreateBuffer(NULL out)       hr=0x00000001 expected=0x00000001 PASS
CreateTexture1D(NULL out)    hr=0x00000001 expected=0x00000001 PASS
CreateTexture2D(NULL out)    hr=0x00000001 expected=0x00000001 PASS
CreateTexture3D(NULL out)    hr=0x00000001 expected=0x00000001 PASS
CreateBuffer(valid out)      hr=0000000000 expected=0000000000 PASS
CreateTexture1D(valid out)   hr=0000000000 expected=0000000000 PASS
CreateTexture2D(valid out)   hr=0000000000 expected=0000000000 PASS
CreateTexture3D(valid out)   hr=0000000000 expected=0000000000 PASS
9 check(s), 0 failure(s)
```

`0x1` is `S_FALSE`: the description passed validation and nothing was created.
The test exits 0 only when every check passes.

## Actual behaviour (unpatched wine-11.22)

The test prints the device-creation line, then the first NULL-output call
(`CreateBuffer`) takes an unhandled page fault on write to address zero and
Wine starts winedbg; the `CreateBuffer(NULL out)` line is never printed.
`WINEDEBUG=+seh` excerpt from a fresh prefix:

```
D3D11CreateDevice            hr=0000000000 expected=0000000000 PASS
0024:trace:seh:dispatch_exception code=c0000005 (EXCEPTION_ACCESS_VIOLATION) flags=0 addr=00006FC959883AC8 (d3d11.dll+00013ac8)
0024:trace:seh:dispatch_exception  info[0]=0000000000000001
0024:trace:seh:dispatch_exception  info[1]=0000000000000000
0024:trace:seh:dispatch_exception rip=00006fc959883ac8 rsp=000000dcfe27fd00 rbp=000000dcfe27fe40 eflags=00010246
0024:trace:seh:dispatch_exception rax=000000dcfe89c390 rbx=0000000000000000 rcx=00006fc9598a9041 rdx=00000000ffffffff
0024:trace:seh:dispatch_exception rsi=000000dcfe882c78 rdi=000000000000000c  r8=0000000000000073  r9=0000000000000003
0024:trace:seh:dispatch_exception r10=00006fc9598a9040 r11=000000dcfe8a0910 r12=000000dcfe2abcd0 r13=0000000000000000
0024:trace:seh:dispatch_exception r14=0000000000000001 r15=000000dcfe2a0fd0 mxcsr=00001f80 cs=0033 ss=002b
wine: Unhandled page fault on write access to 0000000000000000 at address 00006FC959883AC8 (thread 0024), starting debugger...
```

`info[0] = 1` is `EXCEPTION_WRITE_ACCESS`, `info[1] = 0` is the faulting
address; `rbx = 0` is the NULL output pointer being stored through. The
`d3d11.dll+0x...` offset is build-dependent — the invariant is
`*buffer = &object->ID3D11Buffer_iface` at `device.c:4080` for the call the
test hits first, and `*texture = &object->ID3D11Texture2D_iface` at
`device.c:4114` for the call mpv hits first.

## Real-world impact

mpv's D3D11 renderer probes the maximum texture dimension exactly this way:
`find_max_texture_dimension()` in `video/out/d3d11/ra_d3d11.c` calls

```c
if (FAILED(ID3D11Device_CreateTexture2D(p->dev, &desc, NULL, NULL)))
    return;
ra->max_texture_wh = desc.Width;
```

(<https://github.com/mpv-player/mpv/blob/b1b03bd347359ea9286cd1615259a555fd6616e2/video/out/d3d11/ra_d3d11.c#L2260>,
line 2260 at the mpv commit `b1b03bd3` that last touched the file). `S_FALSE`
is not `FAILED`, so the loop keeps doubling the size; Wine must return
`S_FALSE` here. Instead the first call kills the process before the first
frame. Any libmpv client that renders through the d3d11 RA is affected: this
was hit while investigating a bundled `mpv-2.dll`, whose top stack frame is
`mpv-2.dll+0x118e43` directly above the fault (private minidump retained, not
attached — the host application is commercial).

## Root cause and patch

`d3d11_device_CreateTexture2D` (and the three sibling methods) validates and
creates the resource, then dereferences the output pointer without checking
it. The fix is to release the just-created object and return `S_FALSE` when
the output pointer is NULL. That is exactly what Windows documents.

The patch itself is `patches/0003-d3d11-null-output-resource-creation.patch`
(attached to the report; not duplicated here). It adds the same guard to each
of the four methods, immediately after the resource is created and before the
store through the output pointer: if the output pointer is NULL, release the
object — the caller receives no reference — and return `S_FALSE`. Description
validation and failure paths are unchanged. With the patch the test passes
all nine checks; without it the first NULL call crashes as shown above.

A conformance test should accompany the patch upstream (the natural place is
`dlls/d3d11/tests/d3d11.c`); the standalone test above is what was used here
to verify the fix: unpatched it crashes, patched it prints nine PASS lines
and exits 0.

## Related prior art: bug 60467 (not a duplicate)

Bug 60467 ("BioShock 2 Remastered crashes when applying display settings: NULL
output in D3D11 FinishCommandList", CLOSED FIXED) is the same *shape* of bug in
a neighbouring method: `FinishCommandList(FALSE, NULL)` also stored through a
NULL output pointer. Wine's fix (MR12491) creates the command list, releases
it and returns `E_UNEXPECTED`; it is present in wine-11.22 at
`dlls/d3d11/device.c:2740`.

It is a different contract, so neither the bug nor the fix covers this report:
`FinishCommandList` discards the recorded commands and fails with
`E_UNEXPECTED` when the output pointer is NULL, whereas `CreateTexture2D` and
the other resource-creation methods explicitly document `S_FALSE` as the
"validation passed" result. What carries over is the pattern — create,
release, return the method-specific HRESULT — which is exactly what this patch
does for the four resource methods. device.c:2740 is useful precedent that
this shape of change is acceptable to Wine.

## Attachments to file

1. `probe/d3d11_null_output_test.c` — the self-checking test source
   (text/plain).
2. `docs/test-unpatched.txt` — the raw `WINEDEBUG=+seh` output from the
   unpatched run (text/plain; 74 lines, attached rather than pasted into the
   comment field).
3. `patches/0003-d3d11-null-output-resource-creation.patch` — proposed fix.

No download link or installer SHA1 is needed: the test program is the test
case and needs no application.

## Before filing — checklist

- [x] Reproduced on wine-git `c9afae1` (11.22), the latest development
      version when this was written.
- [x] Clean prefix created by `wineboot -i`, default `z:` mapping, no DLL
      overrides, no native DLLs, no wrapper.
- [x] `dlls/d3d11/device.c` reverted to the stock file for the test; the
      crashing `d3d11.dll` was built from it.
- [x] Duplicate check: Bugzilla's possible-duplicates list on the filing form
      (seven reports) contains nothing that matches resource creation with a
      NULL output pointer; the closest, bug 60467, is the `FinishCommandList`
      case analysed above, has different semantics and is already fixed in
      this build. Scripted quicksearch is blocked by bugs.winehq.org's Anubis
      proof-of-work gate, so the form's list plus web search is the evidence.
- [ ] The surrounding Wine tree used for testing carries unrelated local
      patches for a different investigation (configure, msi, ntdll, win32u);
      none touch d3d11, but policy says file against an unmodified build.
      Rebuilding stock wine from the same commit and rerunning the test is
      the only step left if strict conformance is required.
