<div align="center">
  <img src="image/aevum-mark.png" width="150" alt="Aevum">
  <h1>Aevum</h1>
  <p><b>A runtime for 3D characters and worlds.</b></p>
  <p><sub>MPL-2.0 · WebGL2 engine · 32-bit x86 kernel · RV32 Fortuna kernel · hand-written RISC-V machine</sub></p>
  <p><b>English</b> · <a href="README.zh-CN.md">简体中文</a></p>
  <p><a href="https://origintech.live/products/aevum?o=00dc650"><img src="https://origintech.live/badge.svg" width="200" height="44" alt="Featured on Origin Tech"></a></p>
  <p><a href="https://gitcode.com/AevumArk/Aevum"><img src="https://gitcode.com/AevumArk/Aevum/star/new_badge.svg" height="44" alt="Aevum on AtomGit"></a></p>
  <p>
    <a href="https://github.com/Sky-zixin-yucai/Aevum/actions/workflows/ci.yml"><img src="https://github.com/Sky-zixin-yucai/Aevum/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-MPL--2.0-blue" alt="License: MPL-2.0"></a>
    <img src="https://img.shields.io/badge/toolchain-gcc%20%C2%B7%20MSVC-informational" alt="Toolchain">
  </p>
  <p><sub>Hosted on <a href="https://gitcode.com/AevumArk/Aevum">AtomGit</a> — the domestic open-source platform: same commits, faster access from mainland China.</sub></p>
</div>

<br>

<p align="center"><img src="docs/assets/readme/world-clear-day.png" width="880" alt="A clear day in the current world build"></p>

<p align="center"><sub>Terrain, grass, trees, lake and sky rendered by the engine at runtime.</sub></p>

Aevum is an open-source runtime for 3D characters and worlds. The repository carries two tracks that meet in the middle:

- **Render engine** — WebGL2 character rendering, PMX/MMD, VRM/glTF, Live2D, plus terrain, weather, water, vegetation and LOD.
- **Kernel** — a runnable 32-bit x86 bare-metal kernel, and Fortuna, a new kernel written from scratch for RISC-V.

Code is MPL-2.0. Models, motions and textures keep their own licenses; putting them in this repository does not relicense them.

## Repository layout

| Part | Path | State |
| --- | --- | --- |
| Render engine | `engine/` | Runs. `validate.html` is the main verification entry. |
| x86 bare-metal kernel | `machine/x86/` | Behaviour and test reference for Fortuna, and the AEVUM startup panel: disk list, partition tables, `Enter` hands the selected disk back to the BIOS. Renders an 80×25 character grid in VGA text mode (720×400), reads disks through an 8-deep virtio-blk ring in front of a shard pool. Process/scheduling features stay frozen. |
| Forge workbench | `interface/web/forge/` | 3R manipulator tree, viewport, inspector, body description, manual targets, GRAB/SWEEP demos; a vehicle avatar with four wheel joints and four camera modes |
| Fortuna kernel | `src/kernel/fortuna/` | Written from scratch, targets RISC-V. S-mode kernel, U-mode shell, per-process Sv32 spaces, signals, pipes, FortunaFS on virtio-blk, virtual memory with shards, and a resident fixed-point network. |
| RV32 machine | `tools/machine/` | A hand-written RV32 machine that boots Fortuna ELFs: Win32 window build, Linux console build, Windows batch verifier |
| Serial bridge | `src/kernel/host/bridge/` | Turns the kernel's COM1 delta frames into WebSocket messages and sends `B/J/R` back |
| Web / desktop layer | `interface/` | world, desktop, console; not part of the engine core |
| Desktop gateway | `interface/web/mrhua/`, `src/architecture/libertas/` | MrHua window shell and FastAPI local gateway: launcher, chat and quiet room, dev tools (hash lookup, candidate sweep, read-only layer and scope), listening on `33652` via `python mrhua.py serve` |
| Fortuna board profile | `src/kernel/fortuna/arch/riscv/esp32s31/` | Same kernel, board bring-up path: TIMG0-driven 100 Hz tick, serial intent intake, behaviour core on the board |
| Control plane | `control/` | Runtime registry, process start/stop, status roll-up, in-memory relay |
| Archive | `ops/scripts/attic/` | Not built. USB debugging scripts and a cardboard toy-car shell sketch, kept for reference |

## Status

| Track | Runs today | Not yet |
| --- | --- | --- |
| Engine | WebGL2 world with terrain, weather, water, vegetation, LOD; PMX, VRM, Live2D characters | PBR/MToon, SpringBone, VRM expression morphs, Live2D physics3 |
| x86 kernel | Boots in QEMU in 720×400 text mode, 3R arm control, ring3 tasks, COW fork, signals, pipes, console fds, pool stress; reads disks through an 8-deep virtio-blk ring with a 64-shard prefetch pool (~35 MB/s on a USB SSD), and the startup panel `Enter` chainloads a whole disk into its own bootloader (verified: Kali boots to its login screen) | FS (other than the read-only ramdisk), ELF loader, SMP; process/scheduling features frozen |
| Fortuna | Boots in QEMU RV32 `virt` and on the RV32 machine, U-mode shell, fork/wait, signals, pipes, FortunaFS, demand-paged shards, memoria as pid 2 | swap, COW, `mmap`, nested directories, full job control |
| RV32 machine | Loads Fortuna ELFs into a Win32 window at ~62 fps instruction budget, console build runs the same images | virtio-blk/net devices, window resize |
| Desktop gateway | The window shell runs locally: chat, quiet room (full context, nothing on disk), hash dictionary lookup, candidate sweep (250k per run, up to 256 in flight, header templates), read-only layer and scope (allowlist, path sweep, NVD version-range fingerprints, ranked candidate queue) | Sweeps still leave through one egress IP; graph windows are mostly shells, the coop window runs (lists directories, reads source with line numbers, edits and saves, reopens where it left off) |
| Fortuna board profile | 100 Hz tick on an ESP32-S31 dev board (TIMG0 interrupt, time base counted at the measured 80 MHz); behaviour core on the board with the control loop in the interrupt; serial intent intake; the car's shape and collision live outside, the kernel only exchanges joint targets | Wireless link, sensor tasks, board-level VFS |
| Behaviour intelligence | 12M-parameter token-level language model on a 50,257 BPE table, 59 shards of corpus, holdout 9.89 nats (best 9.8927); one step on the card matches the host bit for bit | Holdout has stopped moving; architecture not yet changed |

## Render engine

`engine/` is a standalone WebGL2 character renderer. It does not depend on the desktop shell and does not mix UI business into the engine directory. Each model format keeps its own parser and GPU pipeline; PMX, VRM and Live2D are not forced into one internal format.

| Capability | Implementation |
| --- | --- |
| PMX / MMD | PMX mesh, material, bone and morph parsing; VMD sampling and playback; WebGL2 skinning, toon shading, sphere maps, outlines |
| VRM / glTF | GLB/VRM parsing, humanoid bones, glTF accessors, skinned rendering |
| Live2D | Cubism Core, moc3, textures, parameters, drawables, motion3, expressions and motions |
| Animation | State machine, capture, chaining, matching, joint IK, procedural motion, Mixamo→VRM retargeting |
| World | Terrain, weather, water, vegetation, LOD, world render pipeline |
| Graphics infrastructure | WebGL2 context, shaders, buffers, FBOs, post-processing, transform-feedback wind field |

`engine/graphics/` is the single graphics owner for world and desktop. Grass sway is generated each frame by `ComputeSimulator` and read by the grass vertex shader from the `GrassWind` UBO; the world source no longer keeps an equivalent inline sine wobble.

```text
engine/
├─ validate.html              # render verification entry
├─ models.yaml                # public demo catalog
├─ math/                      # vectors, matrices, quaternions
├─ core/                      # ECS, render loop, resource pipeline, scheduling, profiling
├─ graphics/                  # WebGL2, shaders, buffers/FBOs, post-processing, compute
├─ formats/                   # glTF/GLB, VRM, PMX, VMD, TGA, motion3 parsers
├─ loaders/                   # format adapters, retarget cache, LOD
├─ animation/                 # state machine, capture, chaining, matching, IK, procedural
├─ render/                    # VRM / PMX / Live2D / VMD / morph / gaze / blending
├─ character/                 # Live2D bridge, skin materials, deferred extensions
├─ world/                     # terrain, weather, water, vegetation, LOD, world pipeline
├─ legacy/orb/                # older Orb implementation, loaded on demand
└─ vendor/                    # Live2D Cubism Core runtime
```

Run it from the repository root:

```powershell
python -m http.server 8766 --directory .
```

- Verification page: `http://127.0.0.1:8766/engine/validate.html`
- World page: `http://127.0.0.1:8766/interface/web/world.html`

Model paths live only in `engine/models.yaml` or the ignored `engine/assets/models.local.yaml`. Models, motions and textures are not committed; swapping a model means editing the catalog, never hard-coding a path in JS.

| World, rain | World and character, noon |
| --- | --- |
| ![Rain](docs/assets/readme/world-rain.png) | ![Noon](docs/assets/readme/desktop/desktop-noon.png) |

**Current limits.** No PBR or MToon. VRM has no SpringBone and no expression morphs. PMX ankles use hip compensation rather than per-bone foot IK. Animation blending is bone-partitioned with no contact-state weights. Live2D has no physics3, PartOpacity or full Cubism Framework controller. Close-up world assets and materials are still test grade.

## Kernels

Two kernel lines live in the repository, and they are not the same thing:

1. **x86 bare-metal kernel** — `machine/x86/`, NASM + C, 32-bit, boots in QEMU.
2. **Fortuna** — `src/kernel/fortuna/`, written from scratch, targets RISC-V.

Fortuna is the active track. The x86 kernel is kept as the behaviour and test reference and does not gain process or scheduling features. One thread of work was unfrozen on it: the startup panel, which reads whole disks and hands one back to the BIOS so the system already installed on that disk boots in the same QEMU window.

### x86 bare-metal kernel (reference implementation + startup panel)

No libc, no desktop OS underneath. The BIOS boot sector loads 128 sectors to `0x80000` and 112 more to `0x90000`, enters protected mode, builds GDT/IDT/TSS, identity-maps 0–4 MB, copies those 240 sectors up to `0x100000` and starts kernel tasks from there. Current build is `kernel.bin = 110,760 B` (240 sectors, 12,120 B spare), `chain16.bin = 648 B`, `disk.img = 1,474,560 B`. The kernel lives at 1 MiB because its BSS had grown past the EBDA at `0x9FC00` and into VGA memory at `0xA0000`, where the loader's BSS clear wiped both.

One addition sits on top of the frozen feature set: disk reads go through an 8-slot virtio-blk request ring (`VIRTIO_BLK_DEPTH=8`) with a 64 × 64 KiB shard pool mapped at `0x800000`, so a window is taken from a shard that is already in flight instead of waiting per sector. Display is the 80×25 VGA text grid the BIOS leaves behind (720×400); `0xB8000` is the only path, and the serial frame bridge reads that same physical memory. A VBE 1280×800 rasteriser existed for a while and was removed: the guest does not inherit the mode after chainload, so it changed nothing for the Kali window while costing image size.

It drives one 3R planar arm in QEMU. Forge sends link lengths `0.62 / 0.52 / 0.24 m`, a `0.20 m` tool and a `0.24 m` base height over `B`. Manual mode accepts `J` joint targets; the `0x03` status frame returns `q/dq/q_target`, end-effector error, `sigma`, manipulability and limit margins. GRAB is performed by Forge doing local 3R IK and marking the block held after joints converge — the kernel receives joint targets only and has no gripper command or task-level GRAB semantics.

| Module | Implementation |
| --- | --- |
| Boot | `robot/boot.asm` reads 128 sectors to `0x80000` in one LBA pass; `loader.asm` clears BSS, loads a 6-entry GDT, enables FPU/SSE |
| Interrupts | 256-entry IDT; PIT at 100 Hz on IRQ0; 8259A remap; `int 0x40` software scheduling gate; `int 0x80` DPL3 syscall gate; `#DE/#BP/#UD/#GP` exception gates |
| Tasks | 16 fixed task slots; 12 × 4 KB dynamic kernel-stack slots from a bitmap pool; unified interrupt frame; `task_yield/block/wake/exit`; priority-weighted `vruntime` scheduling |
| Dynamic kernel threads | `kthread_create/exit/join/stats`: a ring0 task allocates a slot, TID and 4 KB stack at runtime; `exit` leaves ZOMBIE, `join` frees stack, PID and slot and wakes the joiner through `task_block_until()` |
| Context | Interrupt frame saves GPRs and `eip/cs/eflags/user_esp/ss`; `fxsave/fxrstor` per task; TSS `esp0` updated on switch |
| Memory | Kernel page directory/tables fixed at `0x10000/0x11000`; user PD/PT and pages from a 255-page bitmap pool; per-page refcounts |
| Process model | `process.c` owns PCB, PID, parentage, exit code, pending signals/SIGCHLD, handler table and `wait/reap`; `process` is the resource group (TGID), `task` the scheduling entity (TID); threads share AS/fd/signal tables but keep their own kernel stack, user stack and FPU state |
| ring3 | 12 address-space slots; two linked images share VA `0x400000`; V page runs A/B/C/D/F, X page the console, Y the pool and S the 100-round fork/wait stress |
| User exec | `eax=13 exec(image_id, argv, envp)` keeps PID/PPID/slot, swaps AS, parses `argv/envp` (4 entries, 31 chars each) into a SysV-style stack |
| fd and pipes | 8-slot fd table per process; fd 0/1 console, pipes from 2; refcounted pipe endpoints; 4 × 64 B ring buffers; `read_block`/`write_block` with -2 timeout, -3 EINTR |
| COW fork | Writable user pages cleared RW and marked shared; second fork keeps the COW bit; write faults copy, refcount zero frees |
| Signals | Pending bitmap + `sigactions[32]`; `kill(pid,sig)` self/child only; SIGSTOP freezes, SIGCONT resumes, SIGKILL unfreezes first; delivery before returning to ring 3; user-stack 64-byte signal frame and `sigreturn` |
| Fault isolation | `#PF` records `CR2/ERR/EIP/CS/PID`; heap zero-fill retry, COW copy retry, guard/RO/illegal → SIGSEGV for the current process only |
| Kernel faults | `K` writes `0x00400000` from a kernel task; the panic page prints frame and flags; `R` installs a temporary PDE 1, completes the store and returns via `iret` |
| PCI | `0xCF8/0xCFC` mechanism #1, `pci_find`, `pci_io_bar`; exists so virtio-blk can locate its I/O BAR |
| Disk probe | `kernel/disk/ata.c` reads IDE sectors by PIO (LBA28/LBA48), walks MBR/EBR chains and GPT entries, and guesses the filesystem from each partition's first sector; `disk.h` routes `blk_read()` by `disk_info.src` |
| Shard reads | `kernel/disk/flow.c` keeps 64 shards of 64 KiB at `0x800000` (PDE 2, PT at `0x1A000`), takes a 128-byte window (64 words) per call and only blocks when that shard has not landed yet; at most 8 requests are in flight, matching the virtio ring |
| virtio-blk | virtio-pci legacy (`1af4:1001`, subsystem `0x0002`, I/O BAR0 `0xC000`); 8 request slots × 3 descriptors, queue at `0x16000` laid out by the device's own `QueueNum`, which is read-only in the legacy spec |
| Display | 80×25 VGA text mode (720×400); `0xB8000` is the only path, CP437 glyphs come from the BIOS; panel and arm pages are both character art, and `vga_flush()` just copies the shadow buffer to physical video memory |
| Startup panel | `D` opens `AEVUM - STARTUP PANEL`: disk list, per-disk detail (sectors, active/ESP/ISO flags, partition size/filesystem/type) and a verdict line; keys are arrows, `R` rescan, `B` run the shard bench, `D` back |
| Chainload | `Enter` copies the selected MBR to `0x6000`, runs a 16-bit trampoline that returns to real mode, identifies the BIOS drive by comparing 512 bytes across `0x80..0x8F`, then `int13`-reads and `retf`s into the BIOS boot chain; the virtqueue is handed back to SeaBIOS first (`sea_pfn`), or its `int13` waits forever on a ring we replaced |

**P8 acceptance data (historical).**

| Item | P8 value |
| --- | --- |
| `kernel.bin` | 75,336 B, under the 98,304 B (192-sector) limit, 22,968 B spare |
| Load base | `0x80000`; boot read window `0x80000..0x98000` |
| BSS | `0x92660..0x9669C`, cleared by the loader; `AEVUM_KERNEL_END=0x97000` |
| Resident tasks | `control` / `render` / `idle` |
| User tasks | `userA/B/C/D/F`; early fork children reuse PID 8; D joined worker TID 6, main TID 7; detached worker joins to `-1` and the scheduler reclaims its slot; P7.4 group freed by `process_reap()`; P8 `kping` gets TID 4 and stack slot 1, exits 5 |
| COW evidence | D `forks 4 shared 16 live 2 breaks 7`, `last AS4 old 0011C000 -> 0011B000`; child writes `CHLD`, parent reads `PAPA`; second fork keeps the COW bit |
| Fault samples | `#PF count 3`: `0xB8000` write (`cr2 000B8000 err 00000007`), guard write `0x402000`, COW child page write |
| Synchronous exception | child `1/0` → `#DE`: `pid 8 eip 004003CE sig 8 SIGFPE hdl 1`; `sigreturn` advances past the two-byte `div ecx` to `0x4002A8`; parent `wait 8` gets `00000009` |
| Process loop | four rounds: child `exit(7)`, handler `exit(9)`, exec `exit(10)`, pipe `exit(12)`; all four SIGCHLD consumed, `pend 00000000` |
| exec evidence | `P4 exec 8 wait 8 st 0000000A img 1 EXEC OK arg 2 env 2`; PID 8 unchanged, new stack `esp=0x403FC8` |
| pipe evidence | `P4.3 pipe 8 wait 8 st 0000000C fd 2>3 r4 PIPE OK`; fd 3 survives exec; `pipe obj 0` after both ends close |
| Console fd | `pid 4 child 5 out 14 child EXIT 14 CLOSE OK`; parent `close0 0 close1 0 r0 -1 w1 -1` |
| Thread group | `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK`; `TEST ... thr OK det OK`; `THR 1 TID 7` |
| Pool | `task 12/16 proc 9/12 AS 9/12 kstack 9/12 live 9 root 4 children 8/8 POOL OK`; PID 4..12 map to stacks `0x201000..0x209000` |
| Stress | two independent runs both `round 100/100 first 5 -> 5 live 1 state STRESS OK`; `PHYS 6/255`, `proc/AS/KSTK 1/12`; ASID moves 1 → 102 and is reused |
| Physical pool | `PHYS PAGES 20/255`; no ZOMBIE, PID, page, fd or pipe leak after stop |
| Kernel fault | `#PF task 2 render cs 00000008 cpl 0 eip 000B4BB1 cr2 00400000 err 00000002 cr3 00010000`; `P=0 W/R=1 U/S=0`; `R` recovers, image window `0x80000..0x97000`, `fault count 8` after several V/Y/X rounds |

The full P2–P8 construction log lives in [`machine/x86/README.md`](machine/x86/README.md), with module ownership in `machine/x86/CONSTRUCTION.md`.

**Startup panel and chainload (verified 2026-12-25).** `D` opens the panel; the list shows `0 QEMU HARDDISK 1.4 MB MBR 0 part` (`os.img`) and `1 VIRTIO BLK 931.4 GB MBR 2 part` — a whole Kali install on a USB SSD passed through with `\\.\PhysicalDriveN`. Selecting it gives `ext4 923.4 GB *ACTIVE` + `swap 7.9 GB`, channel `virtio-blk`, and the verdict `active flag -> boot via Legacy BIOS`. `Enter` copies that MBR to `0x6000`, the 16-bit trampoline probes `0x80..0x8F` until 512 bytes match, hands the virtqueue back to SeaBIOS, and jumps: `GRUB loading.` → `Welcome to GRUB!` → Kali boot menu → `Booting Kali GNU/Linux` → `Loading initial ramdisk` → Plymouth → the LightDM login screen, all in the same window. After the handoff the guest sets its own video mode, so the kernel's text grid does not carry over.

On the panel, `B` runs a 64 MiB shard bench — `1820ms 35MB/s 288070win/s`, `1930ms 33MB/s 271651win/s`, `1580ms 40MB/s 331827win/s` (`shard1024 miss1011 hit523277 d8`). The numbers are read off the panel, not estimated.

| Panel, virtio disk selected (923.4 GB ext4 + 7.9 GB swap) | After Enter: Kali's own loader running in the same window |
| --- | --- |
| ![x86 startup panel](docs/assets/readme/kernel/x86-panel-virtio.png) | ![Chainload into Kali boot](docs/assets/readme/kernel/x86-handoff-kali-boot.png) |

![Kali login screen reached through the handoff](docs/assets/readme/kernel/x86-handoff-kali-login.png)

**Limits.** Single core, flat segments, fixed 255-page pool. No filesystem, no ELF loader, no queued or realtime signals, no per-thread pending masks, no process groups or sessions, no user `sigprocmask`, no FS/GS/TLS, no AVX/XSAVE. `SA_RESTART` covers only a user handler returning through `int 0x80`. The 12 × 4 KB kernel stacks are a fixed pool without guard pages. This is a teaching and validation kernel, not a production one.

**Visual record.**

*Workbench, P8 era.* Structure tree on the left, QEMU kernel window in the middle, 3D viewport and inspector on the right. The kernel reports `q1 67.9° / q2 -76.8° / q3 -56.5°`; the viewport turns the same angles into a visible arm and shows `TRACKING ERROR 4.78 mm`. `TASK SCHED P3/31`, `nullsp ON` and `kthr 4 s5 OK` show scheduling, null-space projection and the dynamic kthread running while the arm moves.

![AEVUM FORGE workbench](docs/assets/readme/kernel/forge-arm-workspace.png)

*Startup, faults and recovery.*

| COW + signal frame + handler + physical pool | Kernel-mode `#PF` controlled probe |
| --- | --- |
| ![COW, signal frame and pool](docs/assets/readme/kernel/kernel-ring3-sigframe.png) | ![Kernel-mode #PF probe](docs/assets/readme/kernel/kernel-kernel-pf.png) |

![Main screen after R](docs/assets/readme/kernel/kernel-recover-main.png)

*Observation pages, P4–P5.*

| P4.2 exec argv/env (PID 8 unchanged, arg 2 / env 2) | P4.3 pipe and fd inheritance (`PIPE OK` after exec) |
| --- | --- |
| ![P4.2 exec](docs/assets/readme/kernel/kernel-p42-exec.png) | ![P4.3 pipe](docs/assets/readme/kernel/kernel-p43-pipe.png) |

**P4.4 console fd 0/1.** `CON:a` / `FD01 OK`; `pid 4 child 5 out 14 EXIT 14`; `close0 0 close1 0 r0 -1 w1 -1`; `out 14 uart 14`. After the parent closes its own 0/1, the child still holds inherited endpoints.

![P4.4 console](docs/assets/readme/kernel/kernel-p44-console.png)

**P5.1 pool and dynamic kernel stacks.** `task 12/16 proc 9/12 AS 9/12 kstack 9/12`, `live 9`, `root 4`, `children 8/8`, `POOL OK`; PID 4..12 map to stack tops `0x201000..0x209000`.

![P5.1 pool](docs/assets/readme/kernel/kernel-p51-pool.png)

**P5.2 four observation pages.**

| SLOTS (ZOMBIE PID 8, window 1-10/12) | TREE (real PPIDs, `CH 1 W 1`) |
| --- | --- |
| ![P5.2 SLOTS](docs/assets/readme/kernel/kernel-p52-slots.png) | ![P5.2 TREE](docs/assets/readme/kernel/kernel-p52-tree.png) |

| ADDRESS (6 VMAs + PTE R/W probes) | FD/SIG (fd0/1, SIGFPE, #PF) |
| --- | --- |
| ![P5.2 ADDRESS](docs/assets/readme/kernel/kernel-p52-address.png) | ![P5.2 FD/SIG](docs/assets/readme/kernel/kernel-p52-fd.png) |

**P5.2 scroll window.** After `PgDn` the window is `3-12/12` with a ZOMBIE selected; the four pages share the selected slot, `SLOT 2..11` all appear, and empty slots show `EMPTY` with pool statistics.

![P5.2 scroll](docs/assets/readme/kernel/kernel-p52-scroll.png)

**P5.3 stress.**

| Run 1: 100 rounds fork/wait (PID 5 → 5, PHYS 6/255) | Run 2: ASID 102, PID/page/stack back at baseline |
| --- | --- |
| ![P5.3 run 1](docs/assets/readme/kernel/kernel-p53-run1.png) | ![P5.3 run 2](docs/assets/readme/kernel/kernel-p53-run2.png) |

*Threads, blocking wait and the read-only ramdisk.*

| P7.1 thread group (`THREAD tid 6 join 0 shared 1`) | P7.2 detach (`det OK`, join returns `-1`) |
| --- | --- |
| ![P7.1](docs/assets/readme/kernel/kernel-p71-thread.png) | ![P7.2](docs/assets/readme/kernel/kernel-p72-thread.png) |

| P7.3 main exits first, worker joins it (`main OK arg OK`) | P7.4 all slots reaped by the last thread (`grp OK`) |
| --- | --- |
| ![P7.3](docs/assets/readme/kernel/kernel-p73-thread.png) | ![P7.4](docs/assets/readme/kernel/kernel-p74-thread-group.png) |

| P7.5 blocking wait/join and lost-wake protection (`blk 7 /1`) | P8 dynamic kernel thread (`kthr 4 s5 OK`) |
| --- | --- |
| ![P7.5](docs/assets/readme/kernel/kernel-p75-block-wake.png) | ![P8](docs/assets/readme/kernel/kernel-p8-kthread.png) |

**P12.1 read-only ramdisk and minimal file ABI.** 120 B ramdisk in rodata: 16 B header (`AEVR`, version 1, count 2), 24 B entries, `hello.txt` 26 B and `motd.txt` 30 B. `eax=32 open(path, flags=0)` allocates from fd 2, `read` advances the offset only after copyout succeeds, `write` is rejected. The image checks open/read/EOF/write-reject/close/illegal-flags/missing-file/motd with failure codes 40..46. Clean `kernel.bin = 89,064 B`, BSS to `0x99D9C`, 612 B below `AEVUM_KERNEL_END=0x9A000`.

![P12.1 ramfs](docs/assets/readme/kernel/kernel-p121-ramfs.png)

### Fortuna (RV32)

`src/kernel/fortuna/` is written from scratch for RV32 and boots under OpenSBI into S-mode at `0x80200000`. The shell runs in U-mode at `0x81000000` behind Sv32 page tables. The only firmware call it makes is `sbi_set_timer` (`trap.c`); the console writes the 16550 at `0x10000000` directly, and the Renode path replaces OpenSBI with a 344-byte M-mode shim. Its platform assumptions are four constants — RAM base `0x80000000`, kernel `0x80200000`, UART `0x10000000`, PLIC `0x0c000000`.

| Area | What exists |
| --- | --- |
| Boot | OpenSBI (a single `sbi_set_timer` call), S-mode kernel at `0x80200000`, Sv32, U-mode image at `0x81000000`; the Renode build uses a 344-byte M-mode shim instead |
| Shell | `help/echo/uptime/ps/pid/fork/spawn/jobs/fg/bg/kill/wait/sig/ppid/orphan/sink/ls/cat/write/cache/touch/append/truncate/exec/clear/exit`; canonical line discipline with arrows, Home/End, Delete/Insert, 8-entry history and Ctrl-A/E/B/F/K/U/W/Y/L/P/N/C/D/Z |
| Processes | 16 static process slots, fd table per process, shell as PID 1, `fork`/`wait`, per-thread 4 KiB kernel stacks, `ps` with `PID TID PRI TSTATE PSTATE BLK` |
| Signals | 32-bit pending bitmap, per-process mask and `SIG_IGN`, handlers plus 148-byte user signal frame and `sigreturn`, alternate stack, `EINTR(-3)` with per-signal `SA_RESTART`, `SIGSTOP`/`SIGCONT`, `pgid`/`sid`, group sends, `SIGTSTP/SIGTTIN/SIGTTOU` |
| Pipes | 4 × 64 B anonymous pipes with endpoint refcounts, `dup`/`dup2`, a one-stage pipeline into `sink`, `EPIPE(-32)` plus `SIGPIPE` |
| Redirection | `cmd > path`, `cmd >> path` with `FD_APPEND`, `cmd < path` |
| Virtual memory | 15.9 MiB promised per shard in up to 4 areas; demand paging on both U-mode and kernel-mode faults |
| Shards | Storage is 1024 × 4 KiB (4 MiB) with a global bitmap; a page is taken on first touch and never returned until the shard is freed |
| File system | Read-only ramfs with the test binaries, plus FortunaFS v1 on virtio-blk: create, append, truncate, remove, rename, inode and root directory writeback |
| Devices | virtio-blk legacy and modern MMIO with an 8-slot write-through cache; virtio-net; PCIe/xHCI/USB host stack, HCI, L2CAP/RFCOMM, HFP SLC, A2DP source |
| memoria | `memoria` as PID 2, 10 Hz, 462 KB of weights resident in its own shard |
| Behaviour intelligence | Cognition core stays character-level fixed-point Q20, 1,447,936 parameters, 16 inputs of kernel truth at 10 Hz; beside it the language model is token-level, 12M on a 50,257 table |
| Machine | `tools/machine/` boots these ELFs in a window or a console, no QEMU |

#### Virtual memory and shards

Two words for two things: **virtual memory** is a wide address range promised to a shard, accounted for but not backed; a **shard** is an isolated physical memory space with one Sv32 page table and one promise. Before F003.28 the two were the same thing — any address not in the page table was an error, and the usable limit equalled the statically assigned pages.

- A shard's table holds up to 4 areas (`base/size/prot`). `vm_space_create_image` promises `0x81008000`–`0x82000000`, 15.9 MiB, without touching the page table.
- Storage is a global pool of 1024 frames of 4 KiB with a bitmap. `frame_alloc` zeroes and hands out a frame; `frame_free` only accepts addresses inside the pool.
- `vm_fault(space, va, write)` checks the area table, takes a frame, writes a `PTE_U_RW` entry, flushes and returns 0. Both U-mode and S-mode faults use it; the kernel path returns without advancing `sepc`, so the faulting instruction runs again.
- Storage is 4 MiB against a 15.9 MiB promise — four times overcommit. Nothing enforces a per-shard quota.

`/vmtest` covers a low write, a cross-window write, the last page, fork isolation, pool exhaustion (SIGSEGV) and an address outside the promise (SIGSEGV).

`memoria` takes one step as one thought: the input is sixteen values of the kernel's own truth — uptime phase, tick jitter, link and audio state, packet rate, receive backlog, process and thread load, disk activity, error pressure, link churn, bias, plus the four the core carries over from its last beat; the output is a set of drives. The shape is one chain unit, three subnets (VKQ / QVK / KQV) with three processors each, and three slots used as time layers. Two plasticity mechanisms: per-channel adaptation (habituation, about a second) and readout Hebbian on a minute scale, gated on novelty, with a pull back toward the prior every 64 steps. It runs at 10 Hz and prints a line every 10 seconds.

Since F003.30 it is a real background process, not a kernel thread. It has PID 2, priority 8 in the fair class, its own shard, and its 462,124 bytes of weights live at the head of its own heap rather than in the kernel BSS. The first `memset` in `mem_init` faults 113 times and takes 113 shards on demand; the log shows `memoria: task 1 pid=2 shard=1` followed by `vm: shard 1/1024 at 0x81008000 kernel`.

<a href="docs/assets/readme/kernel/fortuna-win-ps.png"><img src="docs/assets/readme/kernel/fortuna-win-ps.png" width="720" alt="Fortuna in the RV32 machine: storage 1024 x 4 KiB, memoria as pid 2"></a>

<p align="center"><sub>Fortuna running in the RV32 machine window: <code>storage 1024 x 4 KiB</code>, <code>memoria: task 1 pid=2 shard=1</code>, two kernel shard faults, and <code>ps</code> showing PID 2 in the fair column.</sub></p>

The core still runs in S-mode, so it never returns to U-mode and never receives a signal: `kill 2` sets the pending bit and nothing consumes it. It cannot `fork`, has no `argv/envp`, and does not exit — being resident is the design, not a gap. In the same way, snapshotting, unit growth, hidden widening, the NPC layer and speech generation all exist in `common/memoria/` but currently have no kernel-side caller; the honest list of these gaps lives in [`docs/kernel/fortuna-tasks.md`](docs/kernel/fortuna-tasks.md).

Building and verifying:

```bash
cd src/kernel/fortuna
make            # kernel.elf
make test       # host tests
make run        # QEMU, no disk
make disk
make run-disk   # QEMU with FortunaFS
```

The build is clang + `ld.lld`, `--target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`, `-Werror`. Current `kernel.elf` is 704,576 B: text 188,388, data 434,064, bss 5,380,928 — of which 4 MiB is the 1024-frame page pool and 393 KB is the embedded A2DP clip. Boot output starts with `Fortuna S-mode boot`, `shell ready`, `Fortuna user shell (U-mode)`, then `fortuna> `. `make test` prints `fortuna process tests: OK`, `fortuna fd tests: OK` and `fortuna vfs tests: OK`.

#### Behaviour intelligence

The object of learning moves from data that is guessed back to the world it stands in: no dataset built, just the next token as it arrives off a shard. What changed since the first version of this section is that there is now a real model under that sentence and a number that can be argued with.

The shape is token level: 12M parameters, 50,257-entry BPE table, context 64, hidden 3,328, attention width 128, VQ codebook 8. The corpus is 59 shards, 25.1 GB, about 12.5 billion tokens, eaten 10,000 samples at a time. One RTX 5060 Ti holds about 5,300 samples per second.

The number: holdout cross-entropy 9.89 nats, best 9.8927, against training loss 9.75–9.85 on the same segments. That gap is the honest state of the thing — it is fitting the shard in front of it faster than it is learning the language on the shard it has never seen.

Step is addressed as a lattice index, `lock = eta × 302,672`, never as a bare float. A midpoint goes out with a ±20% band and the engine picks inside it; the midpoint itself walks one lattice step at a time, judged only by the holdout: a new low presses one step down for free, three segments with no effect move one step, and past zero the step turns negative — an anti-learning rate that eats the overshoot it just produced. That negative step recovered 0.030 nats of overshoot in twelve segments, and the deepest point that still helped was around lock -700 (2.4e-3); past it the run collapses instead of improving.

Honest limits. 9.89 nats is a perplexity of roughly 19,900, against 10.82 nats / 50,257 for picking uniformly at random — 2.5× better than blind guessing, no more. Generation through `src/kernel/common/skill/lang/chat_talk.py` returns real words (人民币汇率, 跆拳道, 文化遗址) that refuse to become a sentence, and greedy decoding falls back to commas. And the 12M budget is more than half embedding: the 50,257 × 128 table alone is 6.43M.

The medium was already shown not to be the wall. 40 GB of weights as 9,765,625 pages of 4 KiB on a single 1 TB NVMe drive, one per cent touched per step along a ring; the machine was an i5-14600K with 32 GB of memory, an RTX 5060 Ti, and a consumer SSD.

- Writing the file: 87.7 s at 435 MB/s.
- Training: 60 s for 45 steps, 4.5 billion parameter-passes, 17,166 MB read and written, 571 MB/s effective, 0.75 G multiply-adds per second on the compute side.
- One full pass over the 40 GB: 102 steps, 136 seconds.

That was a capability test, not a convergence run: pseudorandom initial values, no corpus fed. It shows this road runs on personal hardware; it does not show the model has learned.

Scale is no longer capped by data. 12.5 billion tokens is far more than a 12M model can absorb in a useful pass; the binding constraint has moved back to the model itself and to the step schedule that drives it.

The media has to be named. An NVMe drive writes at 1,915 MB/s, so 40 GB lands in 21 seconds; a USB-attached exFAT drive at 15–35 MB/s takes 20–39 minutes for the same 40 GB.

#### Platform

Above S-mode the kernel is platform-free. A board has to supply four things, and each is used in one place:

| Need | QEMU virt | Used in |
| --- | --- | --- |
| RAM base | `0x80000000` | `arch/riscv/linker.ld`, `vm.c` |
| UART | 16550 at `0x10000000`, IRQ 10 | `drivers/uart.c`, `drivers/plic.c` |
| Interrupt controller | PLIC at `0x0c000000`, S-mode context 1 | `drivers/plic.c` |
| Timer | `rdtime` plus `sbi_set_timer` | `trap.c` |

Porting therefore means replacing those four rows — board constants, a UART driver, a timer source and an interrupt controller — and not touching the scheduler, VM, VFS or syscall layer. Any RV32 core with S-mode and Sv32 can run this kernel once it is linked for that board's memory map.

#### Limits

No swap, no COW, no `mmap`. Virtual memory is only promised at shard creation; U-mode cannot promise more. At most 4 areas per shard, every faulted page is `PTE_U_RW`, and no page is ever read-only or non-executable. Storage is not quota'd per shard. Nested directories do not exist. Job control covers `jobs/fg/bg` and `tcsetpgrp`, but not the full POSIX orphaned-group rules. There is no ELF loader — `exec` takes a flat `FEXE` image from VFS. FortunaFS has no block bitmap, no fsck and does not reclaim root directory inodes.

### RV32 machine

`tools/machine/` is a hand-written RV32 machine, independent of QEMU. It implements the M/A/C extensions used by the kernel, Sv32 translation, CLINT/PLIC, the SBI timer call and a 16550 UART, and loads an ELF into memory before starting it.

| Build | Command | Output |
| --- | --- | --- |
| Win32 window | `x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/win32.c -o build/machine.exe -lgdi32 -lcomdlg32 -lshell32 -mwindows` | `build/machine.exe` |
| Linux console | `gcc -O2 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/main.c -o build/machine` | `build/machine` |
| Batch verifier | `x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -I tools/machine tools/machine/rv32.c tools/machine/mtest.c -o build/mtest.exe` | `build/mtest.exe` |

The window build is a 110 × 30 character grid at 1509 × 1049, 16 ms timer, 40,000 instructions per frame. It does not provide virtio-blk or virtio-net, so the kernel drivers fail cleanly and the no-disk path is what runs. Use `Ctrl+O`, drag-and-drop or a command-line argument to load another ELF.

<a href="docs/assets/readme/kernel/fortuna-win-vmtest.png"><img src="docs/assets/readme/kernel/fortuna-win-vmtest.png" width="720" alt="vmtest in the RV32 machine window"></a>

<p align="center"><sub><code>/vmtest</code> inside the window build: all six checks pass, including pool exhaustion and the outside-the-promise case.</sub></p>

### Serial bridge

`src/kernel/host/bridge/serial_bridge.py` reads the kernel's COM1 delta frames:

```text
A5 5A 01 COUNT [row col ch attr] CRC
```

and forwards changed cells over WebSocket to the desktop kernel view. Without the bridge the kernel still writes VGA memory, but the desktop cannot see the frames.

## Forge

`interface/web/forge/` is the control workbench: a 3R manipulator structure tree, 3D viewport, inspector, manual joint targets and GRAB/SWEEP demos.

| Initial scene: block at 1.30 m | After GRAB: tool tip at 1.2396 m |
| --- | --- |
| ![Forge initial](docs/assets/readme/kernel/forge-v26-initial.png) | ![Forge GRAB](docs/assets/readme/kernel/forge-v26-grab.png) |

![Forge and kernel VGA](docs/assets/readme/kernel/forge-arm-vga.png)

The kernel VGA page shows a ±1.45 m workspace, the base cross, `L/R/U/D` markers, joint direction labels, a minimap, target and actual trails, and `vx/vy` decomposition.

Forge's `TOY OFFROAD` is a vehicle avatar on the same 3R control chain: body, `FL/FR/RL/RR` wheel joints and labels, targets still sent as `q_target`, actual angles still returned in `0x03`. `W/S` drive, `A/D` steer the front wheels, the four keys are mutually exclusive, and the steering angle persists — steer first, then apply throttle, and the car follows an arc. Four wheel joints roll from body displacement. Camera modes are free orbit, fixed follow, follow and first person; fixed follow keeps the selected car-relative offset as the car moves.

| Steering, then throttle: 9° front, yaw 0.1027 | Fixed follow: same composition after W×10 |
| --- | --- |
| ![Steer](docs/assets/readme/kernel/forge-vehicle-steer.png) | ![Fixed follow](docs/assets/readme/kernel/forge-vehicle-fixed-follow.png) |

The model is `toy_offroad.gltf`: 36 nodes, 8 meshes, 792 triangles, 6 wheel joints.

## Desktop gateway (MrHua)

`mrhua.py serve` starts a local FastAPI gateway (default `33652`); the page entry is `/interface/web/mrhua/`. The shell is windowed: a launcher lays out every tool, the orb parks at the side, the chat window opens on demand, and each window remembers its own size and position. This track does not touch the engine core; the logic lives in `src/architecture/libertas/`.

| Window | What works today |
| --- | --- |
| Chat | One message per round, streamed from `/api/chat/stream_token`; context is rebuilt from the memory store, and both sides are written back into it |
| Quiet room | Disposable, full context, nothing on disk: persona first, then every round sends persona plus the entire history unchanged, with no truncation; closing the window, hitting 🔥 or reloading drops the session from memory, and the same id cannot be revived |
| Dev tools · hashes | MD5/SHA1/SHA2 family; "recover" is dictionary matching only — pasted, local file, or a public list fetched at runtime, returning plaintext plus index and total, and the dictionary is never stored |
| Dev tools · candidate sweep | Four rule kinds: numeric range, fixed-length charset, list, common paths; up to 250k candidates per run, up to 256 in flight; headers accept `{x}` (candidate) and `{ip}` (random address) templates; stops on the first hit and shows the raw response |
| Read-only layer / scope | Allowlist first: whole-site path sweep, single requests with credentials, raw HTML, HTTP/2, matching against both body and headers; fingerprints checked against official NVD version ranges, and candidates queued for the ranking pass |

Two limits, stated plainly. First, no matter how fast the sweep is, it leaves through one egress IP — a target that rate-limits on the real address still slows you down, and getting around that takes another egress, not more concurrency. Second, these capabilities only act on allowlisted assets you own; the allowlist is `<数据目录>\ctf_allow.json`, and credentials and flags never enter the repository.

## Quick checks

Engine:

```powershell
cd <repo>
python -m http.server 8766 --directory <repo>
```

```text
http://127.0.0.1:8766/engine/validate.html
http://127.0.0.1:8766/interface/web/world.html
```

x86 kernel:

```bash
cd machine/x86
make clean && make all
make run
```

To see the startup panel with a real whole disk, add it as a second drive. The disk is opened writable by default, so anything done inside Kali lands on the physical disk; if you only want to look, add `snapshot=on` to that `-drive` and every write goes to a throwaway overlay that is discarded when the window closes:

```bash
qemu-system-x86_64 -accel tcg -m 2G \
  -drive format=raw,file=os.img,if=ide,index=0 \
  -drive if=none,id=vdisk,file=/dev/sdX,format=raw \
  -device virtio-blk-pci,drive=vdisk -vga std
```

On Windows, `/dev/sdX` becomes `\\.\PhysicalDriveN`. Press `D`, pick the disk, press `Enter`. After the handoff the guest owns the video mode — the kernel's 80×25 grid is not inherited and `-vga std` usually leaves Kali at 1280×800; change it with `xrandr` inside Kali, or cap it from outside with `-device VGA,edid=on,xres=…,yres=…`.

Fortuna on QEMU `virt`:

```bash
cd src/kernel/fortuna
make
make test
make disk
make run-disk
```

`make run-disk` should print `fortunafs: mounted /disk, files 4` and then `fortuna> `. Use `make run` for the no-disk path. `make test` must print all three `OK` lines.

Desktop gateway:

```powershell
cd <repo>
.\venv\Scripts\python.exe mrhua.py serve
```

```text
http://127.0.0.1:33652/interface/web/mrhua/
```

After editing `app-shell.js` or anything under `partials/`, bump the version in `interface/web/mrhua/js/scripts.json`, or the browser keeps running the old script.

## Testing records

Every kernel or Forge test leaves a record in [`TESTING.md`](TESTING.md): object under test, QEMU invocation, serial/bridge ports, steps, evidence from both QEMU VGA and Forge, conclusion and issues found.

## License

Code is **MPL-2.0**; see [LICENSE](LICENSE). Conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md). Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). Repository: `https://github.com/Sky-zixin-yucai/Aevum`; domestic mirror on AtomGit: `https://gitcode.com/AevumArk/Aevum`. Maintainer mail: `open@mrhua.cn`.

Character models, textures and motions keep their original licenses. The code license does not cover these assets.

## Docs

- Engine architecture: `engine/ARCHITECTURE.md`
- Engine file-by-file: `engine/JS-MODULES.md`
- x86 kernel: `machine/x86/README.md`, `machine/x86/CONSTRUCTION.md`, `machine/x86/INTRO.md`
- Fortuna directory notes: `src/kernel/fortuna/README.md`
- Fortuna design: `docs/fortuna/design.md`
- Fortuna usage and acceptance: `docs/fortuna/usage.md`
- Fortuna task log and gap list: `docs/kernel/fortuna-tasks.md`
- RV32 machine hardware route: `docs/kernel/fortuna-tiny.md`
- Desktop gateway (Libertas) directory notes: `docs/libertas/README.md`
- Gateway architecture and API: `docs/architecture/libertas.md`, `docs/api/libertas_api.md`
- Directory boundaries: `STRUCTURE.md`
