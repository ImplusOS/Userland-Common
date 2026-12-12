# Translator — Linux programs for the other CPU

The translator runs a Linux program built for the CPU the kernel was not
built for: x86_64 programs on arm64 ImplusOS, AArch64 programs on x86_64
ImplusOS. The kernel starts it in the program's place (see
`Docs/Architecture/Compat_Layers.md` §7 for the kernel side and the limits);
it loads the program, runs its instructions -- x86_64 code on an arm64 host
through a JIT that compiles it to AArch64 machine code -- and turns its
Linux system calls into the host's.

| `ARCH` (host) | Output | Runs |
|---|---|---|
| `arm64`  | `Build/arm64/Userland/Translator/x86_64.ELF`   | Linux x86_64 programs |
| `x86_64` | `Build/x86_64/Userland/Translator/aarch64.ELF` | Linux AArch64 programs |

It is built with every other app (`make app_build`, picked up from
`Userland/Application/*`) and staged as `/Userland/Translator/`.

## How it is built

A static Linux-ABI program of the host CPU, no C library: the cross `gcc`
in freestanding mode, linked at `0x4000000000` (`USER_CODE_BASE`) with
libgcc (binary128 soft-float for the x87 on arm64, 128-bit division), and
`EI_OSABI` patched to `ELFOSABI_LINUX` so the kernel runs it under its Linux
ABI. Built without `-Wconversion`: an instruction interpreter truncates on
purpose everywhere.

## Source

```
Source/
  xl.h               shared types, the gthread_t, the guest interface
  main.c             command line, ELF loading, initial stack + auxv
  thread.c           run loop, fault recovery, clone/fork, thread exit
  signal.c           guest dispositions and masks, host handler, delivery
  syscall.c          canonical (x86_64-numbered) layer: what the translator
                     handles itself (signals, clone, exit, /proc/self/exe,
                     /proc/self/maps with the guest stack added, ...)
  hostsys_generic.c  canonical -> asm-generic host (arm64)
  hostsys_x86_64.c   canonical -> x86_64 host (identity)
  host.h, host_*.S   host syscall numbers, traps, clone, setjmp, ucontext
  util.c             string functions, printf, logging, mmap, spinlock
  jit.h, jit.c       the JIT's guest-independent runtime: per-thread code
                     and metadata arenas, guest PC -> translation map,
                     indirect-branch table, host PC -> translation (faults),
                     invalidation when trusted code changes
  a64emit.h          AArch64 instruction encoders (the arm64 JIT back end)
  guest/x86_64/      x86_cpu.c (decoder, integer), x86_sse.c, x87.c,
                     x86_sys.c (CPUID, syscalls, rt_sigframe),
                     x86_block.c (block engine), x86_jit.c (JIT, engine
                     selection), x86_ops.h
  guest/aarch64/     a64_cpu.c (integer, branches, loads/stores),
                     a64_fp.c (FP, Advanced SIMD), a64_sys.c (syscalls,
                     rt_sigframe), a64_block.c (translation cache), a64_ops.h
```

The command line is qemu-user's: `<translator> [-0 argv0] [-d] [-strace]
<program> [args...]`; the kernel passes `-0 <argv[0]> <path> <args>`.

## Execution

The x86_64 guest has three engines that compute identical results:

- the interpreter (`x86_cpu.c` + `x86_sse.c` + `x87.c`) -- one instruction
  at a time, the reference (`XL_NOBLOCKS=1`);
- the block engine (`x86_block.c`) -- traces of predecoded "uops" (handler +
  operands), direct-threaded (each handler tail-calls the next,
  `musttail`), the interpreter for forms without a handler of their own.
  The default on hosts without a JIT back end, and under `XL_NOJIT=1`;
- the JIT (`x86_jit.c`, on an arm64 host) -- the default there. A block (a
  run of instructions entered at the top; it continues past conditional
  branches, whose taken side leaves through a side exit) is decoded,
  analysed and compiled to AArch64 code:
  - **Registers.** The sixteen integer registers live in host registers
    (x9-x15, x19, x21-x28) while generated code runs; x20 holds the CPU
    structure, x29 the `gthread_t`. XMM, x87 and MMX state stay in memory.
  - **Flags.** The interpreter's lazy flags are the state between blocks.
    Inside one, a backward liveness pass drops flags nobody reads, and the
    instruction that set the live ones leaves its operands where they are
    (a register nothing overwrites, or a copy in one of four flag
    temporaries): a consumer rebuilds the host condition from them, so
    `cmp` + `jcc` becomes `cmp` + `b.cond` and `test` + `jz` a `tst` +
    `b.eq`. The lazy state is written to memory only at exits, before
    calls into C and for the rare conditions the interpreter's `x86_cond()`
    evaluates. COMISS/UCOMISD keep EFLAGS bits in a register.
  - **Memory.** Guest addresses are host addresses: a load is a load. Each
    access has a "fault site" (host offset -> guest instruction + where the
    pending flags are), so the guest RIP is not stored before it; a fault in
    generated code is mapped back by `guest_jit_fault()`, which rebuilds the
    registers and flags from the host signal context, and the guest gets
    its SIGSEGV on the right instruction with the right state. Every
    instruction does all its memory accesses before writing a register.
    A translation keeps its sites relative to itself (`jsite_kept_t`, 12
    bytes each, plus 8 for the few with a 64-bit immediate), after a 48-byte
    header: they used to take as much memory as the code.
    Once there is a second thread, accesses keep x86's order (TSO). With
    FEAT_LRCPC (the arm64 kernel reports it in `AT_HWCAP`) a general-register
    load is `LDAPR`/`LDAPUR` (acquire) and a store `STLR`/`STLUR`
    (release), a 16-byte SSE store two `STLUR`s, high half first: only a
    store followed by a load may then pass, which is what TSO allows. The
    alternative, a `DMB ISHLD` after each load and a `DMB ISHST` before each
    store (still used for SIMD loads, and without LRCPC), costs ~5 ns per
    store on an Apple M3 against ~0.3 for `STLR`. Acquire/release accesses
    need an aligned address where x86's do not: a misaligned one takes an
    alignment fault (SIGBUS, `BUS_ADRALN`), and `guest_jit_align_fault()`
    puts that guest instruction on a list of DMB-form instructions, drops
    its translation and runs it again -- once per instruction (32768 of
    them; past 3/4 of that the whole process goes back to DMBs). LOCKed
    read-modify-writes, XCHG, XADD and CMPXCHG are `LDAXR`/`STLXR` loops
    plus `DMB ISH` (misaligned ones go to the interpreter).
  - **SSE.** Moves, logic, integer SIMD, unpack/pack, shuffles, shifts,
    PMOVMSKB, scalar and packed FP arithmetic, MIN/MAX, compares and the
    common conversions are AdvSIMD; FP results are checked for NaN and the
    interpreter redoes the instruction when there is one (x86 NaN rules
    differ from AArch64's). So are the XMM forms of SSSE3 (PSHUFB is TBL,
    PALIGNR EXT, ...), and AES-NI and PCLMULQDQ are the host's AES and
    PMULL instructions: AESENC is AESE with a zero key, AESMC and EOR.
    Everything else (x87, MMX, string instructions,
    CPUID...) calls the interpreter for that one instruction from
    generated code.
  - **Linking.** A direct exit jumps to the dispatcher once, which then
    patches the exit's branch to the target block; indirect jumps, calls
    and returns probe a per-thread indirect-branch table inline. Each block
    checks for pending signals on entry, so chained loops still stop.
  - **Code that changes.** A block from a range mapped executable and not
    writable is trusted until that range is unmapped, remapped or made
    writable: `syscall.c` logs those changes and every thread's cache kills
    the affected blocks the next time it enters the dispatcher (a killed
    block's entry is patched to go back to the dispatcher, so branches
    already chained to it stay correct). Any other block compares its guest
    bytes on every entry. A full cache is simply emptied.

  The guest program and its dynamic linker are loaded into one anonymous
  reservation each: the whole pages of every segment are mapped privately
  from the file over it, so the host pages them in on demand (and the
  ImplusOS arm64 kernel shares them between processes); only the partial
  pages at segment ends are copied in with `pread`.

  The host must allow writable and executable anonymous memory and EL0
  cache maintenance (`DC CVAU`/`IC IVAU`, `CTR_EL0`): the arm64 kernel sets
  `SCTLR_EL1.UCI`/`UCT`, as Linux does.

The AArch64 guest has the interpreter (`a64_cpu.c` + `a64_fp.c`) and the
block engine (`a64_block.c`), the default.

Rough numbers on an Apple M3 (Linux VM under HVF), interpreter / block
engine / JIT: an x86_64 benchmark mix (`Tests/x86_bench.c`) 2.36 / 0.61 /
0.06 s; a dash `while` loop of 100,000 iterations 12.9 / 3.8 / 0.26 s;
xkbcomp compiling a full keymap 0.75 / 0.17 / 0.02 s. On arm64 ImplusOS
(same host, HVF), block engine / JIT: the benchmark 1.22 / 0.048 s, the
dash loop 7.6 / 0.26 s, xkbcomp 0.46 / 0.048 s.

## CPU features

CPUID describes a Westmere (family 6, model 0x2C) with SSE, SSE2, SSE3 and
SSSE3, and AES-NI and PCLMULQDQ when the host has AES and PMULL (the arm64
kernel passes those in `AT_HWCAP` from `ID_AA64ISAR0_EL1`). Not reported:
SSE4.x, POPCNT, AVX and up. The interpreter nevertheless has all of SSE4.1
(the inserts and extracts, PBLENDVB/BLENDVPS/PD, PTEST, PMOVSX/ZX, ROUNDxx,
DPPS/PD, MPSADBW, the min/max/multiply forms, ...) and SSE4.2's PCMPGTQ and
CRC32, unreported, because no real CPU with AES-NI or PCLMULQDQ lacks them
and code keyed on those uses them without asking: the AES-NI CTR loops of
OpenSSL, BoringSSL and ring insert the counter with PINSRD, and FFmpeg's
CLMUL CRC (Electron's `libffmpeg.so`) runs a PBLENDVB -- Discord's renderer
died of it (SIGILL) right after login. The JIT runs most of them through
the interpreter's helpers (`sse3_known()`); PTEST, which sets flags, takes
the whole-instruction path. The SSE4.2 string compares (PCMPxSTRx) are not
implemented.

What the guest's libraries pick depends on this. With AES-NI, TLS stacks
use the AES-NI/CLMUL code instead of constant-time software AES and GHASH,
which under translation was most of the CPU time of an HTTPS download (the
Discord installer: `aes_nohw` alone was 40-70% of its samples). The model
is Westmere rather than Sandy Bridge for glibc: it tunes by the model, and
for an AVX-less Sandy Bridge with SSSE3 it would pick the SSSE3 memcpy
(PALIGNR loops) over the unaligned-SSE2 one, which runs best here
(`ld.so --list-diagnostics` shows `Fast_Unaligned_Copy=0x1`).
`XL_NOSSSE3=1` reports SSE3 alone, as before SSSE3 was implemented.

## 32-bit code (WoW64)

Wine runs 32-bit Windows programs inside a 64-bit process, switching the
CPU between 64-bit and compatibility mode (CS 0x33 / 0x23). The x86_64
guest follows that: `x86cpu_t.mode32` is set by a far transfer, `iret` or
`retf` to CS 0x23, and cleared by one back to 0x33. In 32-bit mode:

- 0x40-0x4F are INC/DEC, ModRM 00/101 is an absolute address, addresses
  wrap at 4 GiB, and the stack, near returns and indirect targets are 4
  bytes;
- the opcodes 64-bit mode removed (PUSHA/POPA, DAA..AAS, BOUND, LES/LDS,
  INTO, AAM/AAD, SALC, the segment pushes and pops) are interpreted;
- `int $0x80` emulates `set_thread_area`/`get_thread_area` for the three TLS
  descriptors (selectors 0x63, 0x6b, 0x73), which is how Wine gives the
  32-bit TEB its %fs; `syscall` is #UD;
- the JIT translates 32-bit code into a second per-thread cache
  (`gthread_t.engine32`), since the same bytes decode differently in the
  two modes. Anything without a 32-bit translation runs through the
  interpreter and ends the block. `XL_NOJIT32=1` runs all 32-bit code
  through the interpreter (`x86_run32()`).

MMX (the integer SIMD instructions without a prefix, on `mm[]`) is
translated natively for what 32-bit OpenSSL runs most: PAND/PANDN/POR/PXOR,
PADDQ/PSUBQ, the packed add/sub/compare/min/max/unpack/multiply ops that
have a 64-bit NEON form, PSRLQ/PSLLQ by an immediate, MOVD and MOVQ to and
from `mm`, PMULUDQ, PINSRW and PEXTRW (`mmx_plan()` / `e_mmx_native()` in
`x86_jit.c`). OpenSSL picked these paths while CPUID reported SSE2 but no
SSSE3, PCLMULQDQ or AES-NI. In Steam's bootstrapper they had been 3.7
million helper calls a second, each spilling and reloading every guest
register. Verify mode (`XL_JIT_DEBUG=v`) compares `mm[]` too.

## Address space for Windows programs

Guest and host share one address space, laid out by the kernel. On arm64
that is the kernel's shadow windows below 4 GiB, the 4 GiB window, nothing
else below 256 GiB, and the mmap arena from 1 TiB. When the kernel has the
4 GiB window (one probe at start, `main.c`), the guest may not map Wine's
top reserved area `[0x7ffffe000000, 0x7fffffff0000)`. `MAP_FIXED_NOREPLACE`
there fails with `EEXIST` and `MAP_FIXED` with `ENOMEM` (`syscall.c`, the
`C_mmap` case).

- Wine serves ordinary memory from its reserved areas first. For a 64-bit
  program built for high-entropy ASLR, it gives up the low ones at start
  (`virtual_set_large_address_space()`).
- That program's heap, stacks and file views then came from 128 TiB. The
  64-bit Steam client keeps lock-free list nodes as
  `(pointer << 21) | counter`, which allows 43 bits of address, and crashed
  on its first one (a NULL+8 read in `rep movsq`). Windows hands out such
  memory bottom-up, below 8 TiB.
- Without the area, that memory comes from `mmap(NULL)`, the arena. What
  Wine has to place above 4 GiB, searching upward from there, lands in the
  4 GiB window: kernel stacks, and a 64-bit image whose preferred base is
  taken.
- Without the window, the same rule broke `wineboot`. Those searches have
  nowhere to go, because 4 GiB is the identity map. So the rule applies
  only when the probe finds the window.
- A probe is refused as taken rather than as unavailable, so a top-down
  search steps past the range instead of giving up its whole gap.

`XL_TRACE_MMAP=2` logs every mapping that lands in the top area anyway, and
Wine's fixed mappings of 1 MiB and more below 4 GiB.

## Debugging

At run time (environment of the translated program):

- `XL_DEBUG=1` — log the load and unusual events.
- `XL_NOSSSE3=1` — CPUID reports no SSSE3, AES-NI or PCLMULQDQ, so a
  program takes its SSE2 paths (see "CPU features").
- `XL_STRACE=1` — log every guest system call (canonical names, path
  arguments as strings) with its result; `XL_STRACE=2` also logs the call
  before it is made, which shows a call that blocks.
- `XL_STRACE_MATCH=<text>` — strace only a process one of whose arguments
  contains `<text>`: one Wine program out of the dozen processes a Wine
  start makes, with the variable set for all of them. ASCII case is
  ignored (Wine passes the command line as its starter typed it:
  `steam.exe` for `Steam.exe`), and `a|b` matches either text. The other
  `*_MATCH` switches work the same way.
- `XL_TRACE_MMAP=1` — log file mappings of 1 MiB and up, and count refused
  `MAP_FIXED_NOREPLACE` probes (a line every 100000): Wine searches for free
  address space with them, 64 KiB at a time.
- `XL_FAULT_LOG=1` — log faults near address 0 in 64-bit code with the
  registers. Faults in 32-bit code are always logged, the first 16 per
  thread (`wow64: fault`).
- `XL_DUMP=<seconds>` — a watcher thread logs every guest thread each
  `<seconds>`: the system calls it made since the last round (a thread
  that should be idle but counts thousands is spinning), its 64-bit
  registers (`rax` is the call it is blocked in, `rdi`..`r10` its
  arguments), the frame-pointer chain and the top of its stack, and for a
  WoW64 thread the 32-bit stack it left at its last switch out of 32-bit
  code -- the return addresses into the Windows code that made the call.
  The watcher blocks every signal, runs no guest code, and is started
  again in a fork child (wineserver daemonizes). `XL_DUMP_MATCH=<text>`
  limits it to matching processes. Resolving the addresses: the Wine
  `+loaddll` channel gives the module bases. Each thread's line also lists
  its most frequent system-call numbers and what its JIT caches hold
  (translations, KiB of code and of data, how often they were emptied), and
  `exit_group` dumps the exiting
  thread (who called `ExitProcess`, from where).
- `XL_DUMP_SAMPLE=1` — with `XL_DUMP`: between rounds the watcher samples
  every thread each millisecond and reports per thread how often it was in
  32-bit code, in 64-bit code or inside a system call, plus the busiest
  4 KiB code pages. The PC is the one last written back (block exits,
  helpers, calls), so a page means "around here".
- `XL_WOW_BP=<hex>` / `XL_WOW_DUMP=<hex>` — with `XL_NOJIT32=1`: dump the
  registers when 32-bit code reaches EIP `<hex>`, and memory at the given
  address with them.

A guest that dies of a signal it does not handle gets a line on stderr with
the guest PC, the fault address and the registers; an unsupported
instruction shows up as SIGILL with the instruction bytes.

When a program works with `XL_NOJIT=1` but not with the JIT (x86_64 guest),
these narrow down which translation is at fault:

- `XL_JIT_DEBUG=<letters>`: `s` SSE through the interpreter, `f` flags
  written out after every instruction, `a` LOCKed instructions through the
  interpreter, `c` no chaining and no indirect-branch cache, `1` one
  instruction per translation, `v` every instruction also run by the
  interpreter from the same state and the two results compared (registers,
  XMM, RIP, the flags the instruction defines); the first mismatch at each
  guest PC is logged with its bytes. `v` skips instructions that write
  memory, which cannot be run twice. `m` translates with the memory order of
  a multi-threaded process from the start (so a single-threaded test covers
  those code paths), `r` keeps that order with DMBs instead of LDAPR/STLR.
- `XL_JIT_FBK=<lo>-<hi>`: instruction kinds `lo..hi` (the `K_*` enum in
  `x86_jit.c`) go to the interpreter. Running the program once per kind
  finds the kind whose translation is broken.
- `XL_JIT32_FBK=<k>,<lo>-<hi>,...`: the same for 32-bit code only.
  `1-61` leaves the JIT's 32-bit dispatch with nothing translated, which
  tells a translation bug from one in the plumbing around it.
- `XL_JIT_DEBUG_MATCH=<text>`: `XL_JIT_DEBUG` only for a process one of
  whose arguments contains `<text>` (`v` makes a program far slower, and
  Wine starts many). Before matching ignored case, `Steam.exe` matched
  nothing: Steam is started as `steam.exe`.
- `XL_JIT_SP=<lo>-<hi>`: the same for the native SSE plans (`SP_*`); those
  go through the interpreter's SSE helper instead.
- `XL_JIT_FPC=<lo>-<hi>` (hex, offsets from the program's load address):
  `f` only for the translations that start in that range. Halving the
  range while the program still works finds the one block whose flags go
  wrong in a program too big to step through (it is how the
  `bn_mul_mont` carry bug in Chromium's BoringSSL was found).

At build time (`make ... XL_EXTRA_CFLAGS=...`), for a program the kernel
starts itself (AUTOSTART), whose environment cannot be set:

- `-DXL_DEFAULT_STRACE=1` (or `2`) — strace on by default.
- `-DXL_WATCHDOG=200000000ULL` — x86 guest under `XL_NOBLOCKS=1`: log the
  PC and registers every so many instructions without a system call (a
  guest spinning somewhere).
- `-DXL_PROFILE` — at `exit_group`: trace entries, translations, uops per
  trace, and which instructions still went to the interpreter (with the
  JIT, also the guest PCs that did so most often; 32-bit code's fallbacks
  are counted too). With `XL_DUMP` set, every dump round also prints the
  profile of the interval since the previous round. Rebuild from clean
  (`rm -rf Build/<arch>/Obj/Translator`) when switching it on or off: the
  objects do not depend on the flags.
- `-DJX_CODE_SIZE=... -DJX_META_SIZE=...` — shrink the JIT's per-thread
  arenas (bytes) to exercise cache flushes.

## Testing

The x86_64 guest is checked differentially: a test program that runs
~208,000 instruction/operand combinations (integer ALU with flags,
shifts, multiply/divide, bit ops, SHLD/SHRD and the shifts by CL with
every count class (0, 1, < width, = width, > width) and with the flags
read or not, SSE/SSE2/SSE3 with NaN, infinities and
denormals, conversions, x87; all sixteen conditions read straight after
each flag-setting form with SETcc and with Jcc, including (U)COMISS/SD;
the carry read by ADC/SBB/INC after a logic op or TEST cleared it, over a
stale CF = 1; plain and LOCKed read-modify-writes on memory, aligned and not; every
immediate of the SSE shuffles, every count of the SSE shifts, memory
operands of the SSE forms the JIT runs natively; SSSE3 in its XMM and MMX
forms, AES-NI, PCLMULQDQ, the SSE4.1 inserts and extracts, every PALIGNR
immediate, xmm8-15; SSE4.1 with xmm0 as the blend mask, every ROUNDxx,
BLENDPS/PD, INSERTPS and MPSADBW immediate, DPPS/PD, PCMPGTQ and CRC32 of
every width) prints its results; the same source built for macOS
x86_64 and run under Rosetta gives the reference output, and every engine
must match it line for line. The sources are in `Tests/`:

```sh
# reference (macOS, Apple silicon)
clang -arch x86_64 -O1 -mno-red-zone -msse3 -w Tests/x86_diff.c -o x86_diff-mac
arch -x86_64 ./x86_diff-mac > ref.txt
# under test: a Linux binary, run as <translator> ./x86_diff-linux; PIE,
# because the arm64 kernel cannot place a fixed-address program this low
x86_64-elf-gcc -O1 -mno-red-zone -msse3 -ffreestanding -fPIE -nostdlib -w \
    -c Tests/x86_diff.c -o x86_diff.o
x86_64-elf-ld -pie --dynamic-linker /lib64/ld-linux-x86-64.so.2 \
    -o x86_diff-linux x86_diff.o
# compare, leaving out the CMPXCHG lines: Rosetta sets its flags from
# destination - accumulator, Bochs and QEMU (and this translator) from
# accumulator - destination
diff <(grep -v ^cmpxchg ref.txt) <(grep -v ^cmpxchg out.txt)
```

`-DXD_EXT_ONLY` builds only the 0F 38 / 0F 3A part (with SSE4.1) and the
SHLD/SHRD and shift-by-CL part (58,621 lines), quick
enough to run under each engine (`XL_NOJIT=1`, `XL_NOBLOCKS=1`,
`XL_JIT_DEBUG=v`) through a serial console; with `XL_JIT_DEBUG=m`, `mr` and
`vm` it also covers the multi-threaded memory-order forms (and, through the
misaligned memory operands, the alignment-fault recovery).

`Tests/x86_bench.c` (built the same way, with -O2) is the benchmark behind
the numbers above. Two more programs cover what the differential test
cannot, linked against glibc from the Linux runtime stage (`x86_64-elf-gcc
-O2 -fPIE -ffreestanding -c`, then `x86_64-elf-ld -pie` with
`--dynamic-linker /lib64/ld-linux-x86-64.so.2` against
`Build/x86_64/LinuxRuntime/stage`'s `libc.so.6` and `ld-linux-x86-64.so.2`):

- `Tests/x86_jit_test.c` -- self-modifying code in an RWX page, code
  rewritten under `mprotect`, new code mapped at an old address, SIGALRM
  ending a loop that never leaves its block, and a SIGSEGV whose handler
  checks the registers and flags and fixes the address so the faulting
  store is retried, and REX prefixes that do not count (a REX is ignored
  unless it is directly in front of the opcode: compilers emit
  `48 41 FF E2`, `jmp *%r10`, and the Steam client's web helper died of
  SIGILL on it);
- `Tests/x86_mt_test.c` -- message passing between threads with no fences,
  in lock step, free-running and with 16-byte SSE stores (aligned and not),
  and LOCKed counters and a CMPXCHG spinlock from four threads. The
  free-running form is the one that notices: with the JIT's ordering
  switched off it counts ~190,000 violations in 20 M rounds, the lock-step
  form none.

The interpreters can be exercised on a plain Linux machine of the host CPU
(the translator is an ordinary static Linux program): run
`x86_64.ELF /path/to/x86_64/dash -c '...'` on an arm64 Linux box or VM.
For the AArch64 interpreter there is a shortcut: `make ARCH=arm64
GUEST=aarch64` builds an AArch64-on-AArch64 translator, so its results can be
compared with the same program run natively on an arm64 machine.
