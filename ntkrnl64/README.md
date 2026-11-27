# NTKRNL64

An x86_64 kernel that hosts the Windows NT 3.51 (build 1057) user mode and
NT 3.51 drivers, built on the ReactOS amd64 kernel. This directory holds the
project documentation and tools; the kernel changes live in the ReactOS tree
(`ntoskrnl/`, `sdk/include/ndk/`).

Forked from ReactOS commit `a3772c9df2a1a6f486cf957721956b18ebb19776`
(2026-11-24). Licence: GPL-2.0-or-later, as ReactOS.

## Goals

| Workload | How it runs |
|---|---|
| NT 3.51 32-bit user mode (smss, csrss, winlogon, Program Manager, Win32 apps) | Compatibility mode, `int 2Eh` system calls translated to the native `Nt*` services |
| 16-bit DOS | Stock NT 3.51 NTVDM; real-mode code emulated by Fast486 in a user-mode stub |
| 16-bit Windows | Stock NT 3.51 WOW; 16-bit protected-mode code runs natively through the per-process LDT |
| 64-bit applications | ReactOS's native amd64 path |
| NT 3.51 x86 drivers | "Driver32": compatibility mode at ring 0 in a 2–4 GB legacy window, with IRP and object translation |

Decisions taken so far (change them here if needed):

- The real-mode emulator runs in user mode, not in the kernel.
- NT 3.51 file-system and filter drivers (Driver32 tier 3) are out of scope
  until tiers 1 and 2 work. ReactOS's own 64-bit FAT/NTFS/CDFS are used.

## Phases

0. **Fork and baseline** — done: amd64 boot CD builds and boots to the Live CD desktop in QEMU.
1. **ABI capture for build 1057** — needs NT 3.51 binaries and the 3.51 DDK (not in this tree).
2. Legacy window, compatibility-mode processes, `int 2Eh` personality.
3. **LDT** — first part done (see below); 16-bit stack fix (espfix) still to do.
4. VDM services (`NtVdmControl`) and the user-mode real-mode stub; then WOW.
5. Driver32.
6. 64-bit applications.
7. Hardening: SMP, fuzzing, performance.

## Status

### Done

- **Per-process LDT on amd64** (`ntoskrnl/ke/amd64/ldt.c`, `ntoskrnl/ps/amd64/psldt.c`)
  - `KI_LDT` hangs off `EPROCESS::LdtInformation`; on a process switch the
    per-CPU `KGDT64_R0_LDT` descriptor is rewritten and LDTR reloaded, only
    when the old or new process has an LDT.
  - `NtSetLdtEntries`, `ProcessLdtInformation` (query and set) and
    `ProcessLdtSize` (set).
  - Validation: code/data descriptors only, DPL 3, no conforming code, no
    64-bit (L) segments, no system descriptors or gates. Call gates therefore
    never need emulating.
  - Pointer publication and LLDT happen with interrupts off, so an LDT-change
    IPI is a complete barrier on SMP.
- **NDK fix**: amd64 `LDT_ENTRY` was a 4-byte `ULONG` placeholder; it is now
  the real 8-byte descriptor.
- **Build fix for MinGW-w64 13** (`sdk/lib/gcc-compat/condvar_xp.c`): XP-level
  replacements for the Vista condition-variable imports that libgcc pulls into
  C++ programs.
- **Test** `modules/rostests/apitests/ntdll/NtSetLdtEntries.c`: far-calls from
  64-bit code into a 16-bit LDT code segment and reads through an LDT data
  segment, across a context switch; checks validation and the info classes.
  Passes 16/16 in QEMU.

- **SEH fix for GCC/amd64** (`sdk/lib/pseh/include/pseh/pseh2_64.h`,
  `sdk/cmake/gcc.cmake`). PSEH records a try region as the address range
  between two labels, and GCC defeated it three ways: user-memory accesses
  sank past the end label (no memory clobber), block reordering placed parts
  of try bodies after it, and the exception code lived in a register the
  unwind discards. Kernel faults on bad user buffers then crashed the system
  or returned `STATUS_SUCCESS`, and user-mode `__try` failed too. Fixed with
  compiler barriers at the region edges, `-fno-reorder-blocks`, and a
  volatile exception code. `UserModeException` failures went from 118 to 2;
  `NtQueryInformationProcess` and `NtSetInformationProcess` now run to the
  end instead of crashing the kernel. Regression test:
  `modules/rostests/apitests/ntdll/SehUserBuffer.c` (8/8).

### Known gaps

- `KeIpiGenericCall` is a `__debugbreak()` stub on amd64 upstream, so the SMP
  LDT reload path is untested; the default amd64 kernel is uniprocessor.
- Returning to a 16-bit stack segment leaks bits 16–31 of the kernel RSP into
  ESP; the espfix-style stack is still to do.
- `ThreadDescriptorTableEntry` (thread selector queries) is not implemented on amd64.
- Remaining `ntdll_apitest` failures in `NtQueryInformationProcess` (4),
  `NtSetInformationProcess` (5) and `UserModeException` (2) are upstream
  gaps unrelated to NTKRNL64: unimplemented classes 14, 15, 25 and 32,
  missing privilege checks, and two exception-code details.

## Building

Ubuntu 24.04 packages used: `gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64
binutils-mingw-w64-x86-64 flex bison cmake ninja-build libgmp-dev libmpc-dev
libmpfr-dev qemu-system-x86 qemu-utils python3-pil`.

```bash
mkdir build-amd64
cd build-amd64
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE:FILEPATH=toolchain-gcc.cmake -DARCH:STRING=amd64 -DENABLE_ROSTESTS=1 ../ntkrnl64
ninja bootcd
```

## Testing

```bash
ntkrnl64/tools/run-livecd-test.sh build-amd64/bootcd.iso 'cmd /c X:\reactos\bin\ntdll_apitest.exe NtSetLdtEntries >COM2 2>&1'
```

The script boots the ISO, opens the Live CD desktop, runs the command from
the Run dialog and prints the COM2 output. The kernel debug log is in
`qemu-work/serial0.log`.
