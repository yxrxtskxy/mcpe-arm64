# Technical notes: Minecraft PE 1.1.5 for arm64-only phones

Builds one installable APK, `out/MinecraftPE-1.1.5-arm64.apk`, that runs the original 32-bit
Minecraft PE 1.1.5 on phones with no 32-bit CPU mode (e.g. Snapdragon 8 Elite, Pixel 7 and later).

The game's Java code runs unchanged on the phone's normal 64-bit ART. Only its 32-bit native
libraries (`libminecraftpe.so`, `libfmod.so`) are translated to ARM64 at run time by
[ZettaBridge](https://github.com/ZailoxTT/ZettaBridge), which uses Dynarmic's ARM32→ARM64 JIT.
It also runs the real 32-bit Android linker and bionic, and passes GL/EGL/input/assets/JNI
calls through to the phone.

**Breadix Client** 1.1.5, a modified Minecraft PE 1.1.5, is patched the same way into an app of its
own, `out/BreadixClient-1.1.5-arm64.apk`. It adds a library, `libbworldclient.so`. In its
`libminecraftpe.so` the functions that `GamePatches.java` changes are the original's, byte for byte,
so all of those fixes apply to it too. `tools/games.sh` lists the games.

| Game APK | Its package | The app's package |
|---|---|---|
| `minecraft-1.1.5.apk` | `com.mojang.minecraftpe` | `com.yxrxtskxy.mcpe.arm64` |
| `BreadixClient_1.1.5.apk` | `com.mojang.minecraftbr` | `com.yxrxtskxy.breadix.arm64` |

The build tells the games apart by the package in the APK, not by the file name, and refuses any
other. The two apps install next to each other, each with its own private storage.

## How the APK is put together

```
MinecraftPE-1.1.5-arm64.apk  (package com.yxrxtskxy.mcpe.arm64, lib/arm64-v8a only)
 ├─ GameLauncherActivity      first launch: imports assets/game/base.apk as a plugin
 ├─ ZettaBridge launcher      plugin host: :guest process, stub activities, plugin Context/ClassLoader
 ├─ lib/arm64-v8a/libzbridge.so   translator + JNI bridge + NativeActivity glue
 └─ assets/
     ├─ game/base.apk         the original game APK, unmodified
     └─ zb/                   32-bit Android sysroot (linker, libc, libm, libc++...), guest stubs
                              (libGLESv2, libEGL, libandroid...), zbhost, the arm64 proxy library
```

At first launch the game APK is copied into the app's private storage, and its two arm32
libraries are extracted and fixed up for the modern linker. After that every launch goes straight
into the game.

**Where worlds live.** By default, the game keeps its worlds in the app's private storage, and
uninstalling the app deletes them. The game's "File Storage Location" setting, set to External,
uses `/storage/emulated/0/games/com.mojang` instead, the folder every Minecraft PE version uses. This
needs "All files access": the first time you switch, the app opens that settings page. Once you
allow it, the switch sticks. Without it the game switches back to Application.
(`StorageAccessActivity`; the app requests `MANAGE_EXTERNAL_STORAGE`, because Android 11+ never
grants the old storage permission to it.)

**Custom skins.** "Choose New Skin" opens the system file picker. The launcher copies the chosen
image into its cache and gives the game that copy's path (`ImagePickActivity`,
`PickedImageProvider`). The game used to ask for storage permission first, because it opened the
picked file by its own path. After each import, `GamePatches.java` changes two instructions in
`libminecraftpe.so`, so the skin picker no longer asks. The change is only applied if the
function's bytes match this build of the game exactly.

**Opening worlds and packs.** The app offers to open `.mcworld`, `.mcpack`, `.mcaddon` and
`.mctemplate` files from file managers, browsers and chats. The game's own manifest has filters for
them, but Android only reads the app's. `OpenFileActivity` copies the file, which the other app
lends to it alone, and starts the game or brings it back; the game gets a VIEW intent for the copy
(`OpenedFileProvider`). Files whose URI holds no name, as from the system's file picker, are offered
by the type `application/octet-stream`, and the activity then checks the name.

**Even movement.** `Timer::advanceTime` moves the game on by a clock in whole milliseconds, read
whenever the CPU gets there, while the display shows the frames exactly one refresh apart. The
camera therefore moved too far or not far enough in most frames, on the phones the game was made
for too. `GamePatches.java` points the function at the runtime's frame clock (`frame_clock.h`),
which advances by whole refreshes and follows real time slowly. `setprop debug.zb.frame_clock 0`
gives the game its own arithmetic back at the next start.

**Mouse and keyboard.** The game reads a hardware keyboard itself, but passes a mouse on as a finger:
a click is a tap, and moving, the wheel and the other buttons are lost, on every Android phone. Its
Windows version's code for a mouse is still in the library, so the runtime feeds that instead
(`mouse_input.h`).
- *Events.* A mouse's events are taken out of the input queue and handed to the game's own
  `Mouse::feed`: positions in menus, movement in a world, three buttons and the wheel. Two fingers on
  a touchpad turn the wheel from Android 12 on; older versions report them as a held left button.
- *Capture.* The game calls `AppPlatform::hideMousePointer` when it takes the mouse to look around
  and `showMousePointer` when a menu opens; both are empty on Android. `GamePatches.java` puts
  `svc #0x61` and `svc #0x62` there, and the launcher captures the pointer in between
  (`MouseCapture`, which asks again while Android refuses, and logs `mouse: pointer captured`). A
  touchpad is not captured, as it would then report fingers. Its pointer stays visible, and when it
  rests at an edge Android slides its bars in: at the top, looking up then pauses for some seconds.
- *Wheel.* It turned one way only: the compiler dropped the code for negative steps, as `char` has no
  sign on ARM. `GamePatches.java` restores it in `MouseMapper::tick`.
- *Keyboards that count as a gamepad too*, for a few extra buttons. The game took all their keys for
  gamepad buttons, and no letter did anything. `AInputEvent_getSource` now calls their ordinary keys
  a keyboard's.
- *Typing.* The game's hidden text box was made for a soft keyboard and a finger. With a hardware
  keyboard Enter counts once (twice from Android 14, not at all before) and Esc goes back; with a
  mouse, clicks reach the chat behind the box instead of closing it (`HiddenTextInput`).
- In menus the game knows only Enter and Esc from a keyboard: its key table for Android turns the
  arrows into W, A, S and D, and has no Tab.

**Leaving while it starts.** Two faults in the game's start, both fixed in `GamePatches.java`:
- *A crash.* A window that comes before the game object exists is only noted, and the display is
  started for it once the object is there. The note stayed when the window went away in between, by
  Home or behind the lock screen. The game then started the display without a window, got no GL and
  called a GL function that was not loaded. The code would do the same on a 32-bit phone; here that
  moment lasts about half a second. `engine_term_display` now clears the note.
- *"Minecraft PE isn't responding".* Loading keeps the game's thread busy for 5 to 6 seconds, and
  `onPause` made Android's main thread wait for it. Android gives an app 5 seconds to notice that it
  lost the focus. `onPause` no longer waits; `onStop` and the end of the window still do.

**Xbox Live sign-in.** Not complete yet, see Status. As far as it gets, it takes five things from the
launcher:
- *The game's own services* run in the `:guest` process (`PluginServices`). The Microsoft account
  library binds to one, `MsaSsoService`, before it shows its page.
- *Pending intents* without a mutability flag are allowed again (`OldAppBehavior`), as they are for
  an app of the game's age. The library makes them that way.
- *Activities that Android starts* from those intents are named in the app's manifest.
- *The game's identity.* Microsoft is told which app asks: package name and signing certificate.
  That is the game's, read from the bundled APK (`PluginIdentity`, and `Applications` in place of
  the library's class). Microsoft refuses apps it does not know, so a game APK that is not signed by
  Mojang (a modified or re-signed one) cannot sign in.
- *Today's ticket type.* Microsoft calls the ticket for Xbox Live `urn:passport:delegationcompact`
  now, and the library only takes `urn:passport:compact` (`Objects`, in place of the library's class).

## Layout

| Path | What |
|---|---|
| `android/` | The app (Gradle). Java sources of the ZettaBridge launcher are used in place from `upstream/`; `app/src/main` holds this project's manifest, resources, `GameLauncherActivity`, `GamePatches`, the file opening (`OpenFileActivity`, `OpenedFileProvider`) and two classes that replace the Microsoft account library's own (`com.microsoft.onlineid`). |
| `upstream/` | ZettaBridge and its Dynarmic, vendored, with this project's changes (see below) made in place. `upstream/README.md` names the upstream commits and shows how to list the changes. |
| `tools/` | Toolchain setup, fetch, build and signing scripts. |
| `tests/` | Local load test: Minecraft's libraries through the real guest linker on this PC. |
| `game/` | Put `minecraft-1.1.5.apk`, `BreadixClient_1.1.5.apk` or both here (not committed). |
| `build/`, `out/`, `.deps/` | Generated. |

## Changes to ZettaBridge

In `upstream/ZettaBridge`.

- **`ANativeActivity_*` helpers** (`finish`, `show/hideSoftInput`, `setWindowFlags/Format`): new guest
  stubs (host calls 579-583) forwarded to the framework activity. Minecraft imports
  `ANativeActivity_finish`; without it the library does not load at all.
- **Dropped `DT_NEEDED libOpenSLES.so`** at import (`elf_fixups.cpp`, `fix_guest_lib.py`). The game
  links OpenSL ES without importing anything from it. FMOD's own runtime probe then fails cleanly,
  and FMOD plays through its Java AudioTrack output instead.
- **`libGLESv3.so` guest stub.** A library that renders through GLES 3 lists `libGLESv3.so` as a
  dependency, and without it in the guest the linker refuses to load that library (`library
  "libGLESv3.so" not found`). The stub exports what the `libGLESv2.so` stub does and shares its
  host calls, so no host-call number moved (`gen_stubs.py`). Minecraft PE 1.1.5 itself needs only
  `libEGL.so`; Breadix Client's `libbworldclient.so` needs this.
- **CP15 generic timer** (CNTVCT/CNTFRQ) and a logged no-op for every other unhandled coprocessor
  access. OpenSSL's CPU probe in the game's static constructors reads CNTVCT, and before this
  change Dynarmic aborted the whole process at JIT time.
- **x86_64 test build** of `zbrun`/`zbfix` (placeholder JNI thunk pool). Two WSL1 fallbacks are
  harmless on phones: `MADV_WIPEONFORK` and `memfd_create`.
- **Atomic `STREX`.** The exclusive-store callbacks compared and then wrote as two plain
  operations. A spinlock release from another thread could land between them and be overwritten,
  leaving the lock set with no owner. World loading hung on FMOD's lock at "Syncing pack with
  server…" because of this. They are now one host compare-exchange.
- **Spin-wait rewrite** at import (`elf_fixups.cpp`, not `fix_guest_lib.py`). The game's 45
  `atomic_flag` test-and-set loops get `svc #0x50|rB` on their contended path. The runtime waits for
  the lock byte to clear (`yield`, then `sched_yield`, then short sleeps) instead of
  translated code spinning against the holder.
- **Android plumbing the game needs:**
  - Looper ident registrations (callback-less `ALooper_addFd`).
  - The `AAssetDir` and 64-bit `AAsset` calls.
  - `AInputQueue_attachLooper` reading its 5th argument from the stack.
  - `fcntl` record locks for LevelDB's `LOCK` file.
  - `SIOCGIF*` ioctls.
  - `/data/data/<game package>` aliased to the plugin's data directory. Paths under it that the
    game hands to Java (`NewStringUTF`) are rewritten to the real directory, because the game
    reads some files back through Java. Its custom skin, `custom.png`, used to come back empty:
    black, and then rejected.
  - DNS through netd. The guest's bionic gets its resolver socket from `libnetd_client.so`, and
    an arm64-only phone has no arm32 copy, so every name lookup fell back to `0.0.0.0:53` and
    failed ("Invalid IP address!" for any server name). A guest `libnetd_client.so`
    (`guest/compat/netd_client.c`) provides only the `/dev/socket/dnsproxyd` connection.
- **Launcher.**
  - `org.apache.http.legacy` and `android.test.base` on the plugin class path, as the platform
    gives apps with an old targetSdk.
  - `RECEIVER_EXPORTED` added for those apps.
  - `Resources.getIdentifier` mapping the host package to the game's.
  - `ANativeActivity_onCreate` finding `ZBridge` from any thread.
  - Storage permission requests (`READ`/`WRITE_EXTERNAL_STORAGE`) are answered through "All files
    access" when the host declares `MANAGE_EXTERNAL_STORAGE`. `StorageAccessActivity` opens its
    settings page and returns the user's answer. The plugin context reports both permissions as
    granted while access is allowed.
  - Minecraft's hidden text box (`HiddenTextInput`). The game asks for the soft keyboard once,
    200 ms after it shows the box, and Android ignores that while the box has no focus or layout
    yet. The launcher asks again until the keyboard is there, for three seconds.
  - A stub's new intent is unwrapped for a running plugin activity (`callActivityOnNewIntent`), so
    that a running game gets a file to open.
  - Image picks (`ACTION_PICK` on images) open the system file picker through `ImagePickActivity`.
    The result is a private copy whose MediaStore `_data` column is a readable path
    (`PickedImageProvider`). Old apps open that path themselves. Under scoped storage the original
    path is often unreadable, and Photos or document picks have no `_data` column at all.
- **GL calls served inside translated code.** A host call used to stop the JIT and enter it again.
  That costs more than most GL calls do, and it wipes the JIT's return predictions, so the
  returns that follow went through the slow dispatcher too. At high view distance the game makes
  about 13,000 GL calls per frame.
  - GL calls now run from the `svc` callback itself (`InlineHostCalls`), with the host's FPCR
    restored for the duration.
  - Six calls still stop the JIT, because they allocate guest memory through the guest's
    `malloc`/`free`: `glGetString*`, and mapping and unmapping buffers.
- **Runtime report off the render thread.**
  - The report counted every GL call under two mutexes, with a `gettid` syscall and a clock read.
  - Once a second, whichever game thread came next rewrote the report file with an `fsync`.
  - Now the GL counter is lock-free, the thread id is cached, and counter-only updates are
    written by a background thread (`zb-report`).
- **Short freezes while moving** (found with the freeze tracer below; numbers under Status).
  - *An exclusive monitor without a lock.* Every `LDREX` and `STREX` of every guest thread took
    Dynarmic's one global spin lock, and every `STREX` scanned all 256 reservations under it. The
    game does that for each `shared_ptr` copy, mutex and allocation. When the kernel preempted
    the holder, the other threads spun on their CPUs, so the render thread stayed busy without
    getting anywhere. ZettaBridge's `STREX` already compare-and-swaps against what `LDREX` read,
    so the monitor is now value-checked and takes no lock (see Changes to Dynarmic).
  - *Render thread priority.* Every guest thread inherits the same priority (nice -10), and FMOD
    raises its own threads to -16 and -19. While seven workers built chunks, the render thread
    waited up to a second at a time for one of the six cores an app gets. On its first
    `eglSwapBuffers` it now goes to -16 (`setprop debug.zb.render_nice <n>` overrides it, 0 leaves
    it alone). Threads it creates afterwards start at its old priority.
- **Less memory** (numbers under Status).
  - *Translations of idle threads are released.* Each guest thread translates the code it runs into
    its own cache and used to keep it for good. The Java thread that loaded the game's libraries
    held 138,000 blocks of start-up code, and the chunk workers about 20,000 each. A thread that
    has not run translated code for two minutes now has its cache dropped (`zb-trim` thread,
    `Jit::ReleaseCache`), and the allocator returns the freed pages (`M_PURGE_ALL`). A thread
    that runs again translates what it needs.
  - The translator's per-block bookkeeping is a third of what it was (see Changes to Dynarmic).
- **Cheaper host calls.** The game makes 5,000–9,000 GL calls a frame, and each one paid for
  bookkeeping. A sampled profile showed 1.9% of the CPU in atomic adds on counters only one
  thread writes, and 1.1% in the dynamic TLS resolver (`libzbridge.so` is `dlopen`ed, so every
  `thread_local` is a call). Those counters now use plain stores. The activity slot is one
  thread-local lookup instead of four, plus a table scan. Vertex attributes are a vector, not a
  hash map.
- Diagnostics: per-thread activity dumps, `setprop debug.zb.profile 1` (the busiest guest threads
  with their hottest blocks in logcat every 10 s) and `setprop debug.zb.strace net|all`.
- **Freeze tracer**, `setprop debug.zb.hitch <ms>` (`hitch_trace.cpp`), read when the game starts.
  - Every frame of the render thread (one `eglSwapBuffers` to the next) that takes at least that
    long gets one `hitch:` line in logcat. It splits the frame into translating new guest code,
    syscalls, host calls and spinlock waits, each with its longest single wait. A JNI call names
    its Java method.
  - What is left is guest code. The line also has the thread's time on and off the CPU, its page
    faults and context switches.
  - A `hitch summary:` line follows every 30 s. It says how full the render thread's code cache
    is, and how many blocks all threads hold between them, with the busiest threads.
  - With the profiler on as well, each logged frame names its hottest guest addresses.
  - Off, it costs one test per syscall and host call.
- `PluginStore.importApk(Context, InputStream)` for the bundled APK, and a Windows path fix in
  `check_launcher_bundle.py`.

## Changes to Dynarmic

In `upstream/ZettaBridge/third_party/dynarmic`, on top of ZettaBridge's own two Dynarmic patches.

- **Fast dispatch for the arm64 backend.** The x86_64 backend has a fast-dispatch cache; the arm64
  backend left it as a TODO. Without it, every indirect branch the return predictions miss
  (virtual calls, function pointers, jump tables) did a C++ hash-map lookup. In the profile that
  was about 16% of the game's render thread.
  - The dispatcher now first probes a 64K-entry direct-mapped table in a few instructions.
  - A miss fills the table from the C++ lookup.
  - Code-cache flushes and block invalidation clear the affected entries.
  - The table is anonymous memory, committed only where entries are written.
- **Translation statistics.** `A32::Jit::GetTranslationStats()` reports, readable from any thread:
  - blocks translated and the time spent translating them;
  - full code-cache flushes;
  - code cache use.

  Both backends implement it. The freeze tracer reads it.
- **Value-checked exclusive monitor**, `ExclusiveMonitor(processor_count, value_checked)`.
  - It is for exclusive write callbacks that compare-and-swap against the value the exclusive read
    returned, as ZettaBridge's do.
  - Each processor then keeps its reservation without the global lock. A store leaves the other
    reservations alone, and their own compare-and-swap fails instead.
  - The one difference from real hardware: a change that writes the read value back goes
    unnoticed, as with any compare-and-swap.
  - The default stays as it was. On x86_64 it cannot be combined with `fastmem_exclusive_access`,
    whose inline code takes the lock.
- **Compact block bookkeeping (arm64).** Every translated block used to keep its
  `EmittedBlockInfo`, stored by value in a hash map, with two hash maps of its own: one for
  relinking, one for fastmem faults. Each target also got a hash set of the blocks linking to it,
  and an interval map held a `std::set` per segment. That came to about 1.9 KB of host heap per
  block, and Minecraft PE's 63 threads hold some 630,000 blocks.
  - Now each block keeps one entry in an ordered map by entry point. The entry holds its
    location, size, a sorted vector of block links and a sorted vector of 16-byte fastmem
    entries. The same map answers the reverse lookups.
  - The blocks linking to a target are a vector in one hash map. An `unordered_multimap` there
    doubled the time to load the game's libraries: libc++ walks all of a key's entries on each
    insert, and hot functions are linked to from thousands of blocks.
  - `BlockRangeInformation` (both backends) is an ordered multimap by first address with the
    longest block span. It also removes the entries it invalidates.
  - The result is about 0.55 KB per block, and library loading is slightly faster than before.
- **`Jit::ReleaseCache()`.** It clears the code cache at once, outside `Run`, and gives the
  memory back: the code pages through `madvise(MADV_DONTNEED)`, the fast-dispatch table and the
  bookkeeping.
- **Cheaper translated code (arm64).** Numbers under Status, from emulation; the gain on a phone is
  not measured yet.
  - *Atomics inline.* `fastmem_exclusive_access` now works on arm64, and ZettaBridge turns it on
    there. Each `LDREX` and `STREX` used to save the registers and call into C++; the game has
    about 141,000 of each. `LDREX` is now a plain load that remembers its address and value, and
    `STREX` a host `LDAXR`/`STXR` pair that stores only if memory still holds that value, the same
    rule as the value-checked monitor. An access that faults or is misaligned still goes to the
    callbacks.
  - *Their ordering.* Bionic's locks are Thumb `LDAEX`/`STREX` and `LDREX`/`STLEX` with no barrier,
    so two things the old path's sequentially consistent compare-and-swap had covered now matter:
    - Thumb `LDAEX*` and `STLEX*` were translated as plain `LDREX*` and `STREX*`. They now carry
      acquire and release, as the ARM forms did.
    - The host load inside `STREX` is an acquire. Another thread can take and release the lock
      after the guest's load and leave the same value behind.
    - Without them the game aborted seconds after starting, with `Scudo ERROR: invalid chunk state`.
      With only one of them, a lock and allocator stress test on the phone still fails.
      `qemu-aarch64` on a PC shows neither: the PC's own memory ordering hides it.
  - *Guest floating-point flags stay in the host's FPSR* while translated code runs, instead of
    being read and written around the instructions that may set them. Those register moves are slow
    on many cores. Host code called in between can now leave one of its own sticky flags in the
    guest's FPSCR; the game was not seen to read them.
  - Packed saturating instructions (`QADD8` and the like) no longer set FPSCR.QC, which the guest's
    leave alone.
  - *Conditional blocks* branch on the host's flags when they still hold the guest's, and otherwise
    test one bit where one flag decides. They used to write all four flags to NZCV first.
  - A guest `DMB` is a `DMB ISH` rather than a `DMB SY`, and the halt check at each block link is a
    plain load rather than an acquire.
  - A guest write to FPSCR now changes the host's rounding and flush-to-zero mode at once. It used
    to wait until the thread next entered translated code.
  - With precise faults on, the check after each memory access read the 32-bit halt flag with a
    64-bit acquire. That faults on CPUs before ARMv8.4 when the flag is not 8-byte aligned; it is
    now a 32-bit load.
- **Cheaper translation (arm64).** Blocks translated while playing are what stutters in new terrain.
  - Creating a thread's translator flushed the caches for its whole 120 MiB code area, still empty.
    Now only the few KB just written are flushed.
  - Linking a block to its neighbours flushes the patched instructions, not the whole blocks. No
    flush is done where the CPU says it needs none (`CTR_EL0.IDC`/`DIC`).
  - The emitter's configuration is built once, not for every block, the IR's memory comes in
    smaller pieces, and Dynarmic's self-check of its IR runs only in debug builds.
  - The random generator that picks which register to spill is cheap to set up, and always seeded
    the same: the same guest code now gives the same host code.

## Building (Windows + WSL)

One command, in Git Bash:

```sh
cp /path/to/minecraft-1.1.5.apk /path/to/BreadixClient_1.1.5.apk game/
sh tools/release.sh               # add --install to put them on the connected phone
```

It releases every game that is in `game/` and says which one is not. `GAME_APK=<file>` in front
releases only that one. Minecraft PE's release is in `out/releases/<versionName>-arm64.<versionCode>/`,
Breadix Client's in `out/releases/BreadixClient-<versionName>-arm64.<versionCode>/`:
- `MinecraftPE-<versionName>-arm64.<versionCode>.apk`, or `BreadixClient-...`
- `SHA256SUMS`
- `BUILD-INFO.txt`, which records the game APK, the commit it was built from, the upstream
  ZettaBridge and Dynarmic commits, the signing certificate and the toolchain.

Any missing piece is set up first, and pieces already present are skipped:

| Piece | Comes from |
|---|---|
| Android SDK 35, NDK r29, JDK 17, Gradle 8.11.1 | `tools/setup_toolchain_windows.sh`, checksum-verified |
| arm32 sysroot | `extract_sysroot.sh` in WSL: an AOSP GSI, ~1.2 GB download, needs `debugfs` |
| Boost headers | WSL's `libboost-dev`, copied into `.deps/boost-headers` |
| Signing key | `tools/make_signing_key.sh`, written to `~/.mcpe-arm64` |

Git, curl, unzip, CMake, Ninja and Python 3 must be on `PATH`. WSL is used only while the sysroot or
the Boost headers are missing.

**Versions.** The app's `versionName` is the game's own, read from the game APK at build time
(`1.1.5.1`, or `1.1.5.0` for Breadix Client). For a new release, bump `versionCode` in
`android/app/build.gradle.kts`; both games use it. Re-running with the same `versionCode` replaces
those releases, under the same file names. So bump it before giving an APK to anyone: two different
builds with one name are easy to mix up on a phone.

**Uncommitted changes.** `release.sh` builds the files as they are, committed or not. If some
changes are uncommitted, `BUILD-INFO.txt` says so, because the commit alone would not rebuild that
release. For a quick test build without a release folder, `sh tools/build_apk.sh` builds
`out/MinecraftPE-1.1.5-arm64.apk`, and `sh tools/build_apk.sh game/BreadixClient_1.1.5.apk` builds
`out/BreadixClient-1.1.5-arm64.apk`. `BUILD_TYPE=debug` makes that build debuggable.

**Signing key.** Keep `~/.mcpe-arm64/`, which holds the key and its passwords. An update only
installs over a build signed with the same key.

Local check without a phone (WSL; x86_64 `zbrun` runs the guest through Dynarmic's x64 backend):

```sh
sh tools/wsl_build_host_x64.sh && sh tests/run_mcpe_dlopen.sh
```

## Status

- Built and statically verified: arm64-v8a only, 16 KiB-aligned, v2/v3-signed, targetSdk 35.
- Verified on this PC: the game and FMOD load through the real 32-bit Android linker with every
  import bound, and the game's static constructors run under translation. ZettaBridge's own
  guest suite passes on the x86_64 build, apart from file-syscall cases WSL1 does not implement.
- **Runs on an arm64-only phone.** Tested on an ASUS ROG Phone 8 (Snapdragon 8 Gen 3, Android 16,
  `ro.product.cpu.abilist` = arm64-v8a).
  - Install, launch and the main menu work, and so do touch input and FMOD audio.
  - Creating a world and opening it into play works.
  - Frame rate in one world, standing still, debug builds, display at 120 Hz:

    | View distance | Before the speed-ups | 1.1.5-arm64.2 |
    |---|---|---|
    | 224 blocks | 108–112 fps | 120 fps (the display's limit) |
    | 448 blocks | 39 fps | 57–58 fps |

    The game is CPU-bound on its render thread. Translated game code is the largest share,
    followed by the GL driver.
  - Flying through new terrain in a creative world for 40 s, with the freeze tracer on (two runs
    each):

    | | 1.1.5-arm64.2 | 1.1.5-arm64.3 |
    |---|---|---|
    | Frames of 50 ms or more | 59–73 | 3 |
    | Time spent in them | 10.4–12.8 s | 0.2 s |
    | Longest frame | 680–868 ms | 74–79 ms |
    | Frame rate while moving | 52–57 fps | 95–105 fps |

    The lock-free exclusive monitor makes nearly all of the difference. The render thread's
    priority halves what is left. A 2.5-minute flight afterwards had 3 frames over 100 ms, the
    longest 134 ms.
  - Memory of the game's process (PSS, `dumpsys meminfo`), standing in the same world at a long
    view distance:

    | | 1.1.5-arm64.3 | 1.1.5-arm64.4 |
    |---|---|---|
    | Just after the world loaded | 1,845 MB (native heap 1,184 MB) | 1,040–1,120 MB |
    | Three minutes later | not measured | 880–1,000 MB |
    | Game libraries load in | 3.0–3.3 s | 2.8–3.2 s |

    In the same 30 s, both translate about 635,000 blocks across 63 threads. The second row comes
    from releasing idle threads' translations. Moving again afterwards made no new freezes: the
    workers translate their code again on their own threads.
  - CPU, the whole app standing still at about 110 fps (`simpleperf`):

    | Where | Share |
    |---|---|
    | Translated game code | 73% |
    | FMOD, translated | 4% |
    | Adreno GL driver | 11% |
    | `libzbridge.so` | 7% |

    The GPU load is the game's own rendering. On a 60 Hz display, or with the phone's refresh rate
    left on automatic, the game draws 60 frames a second and uses about half the CPU and a third
    of the GPU.
  - Even movement: in a recording of play at 165 Hz, 53% of the frames were drawn more than 1 ms off
    the moment they were shown at. Replaying the recording through the frame clock leaves about 5%,
    frames the phone could not finish in time. In simulations from 60 to 165 Hz the clock was better
    in every case.
  - Opening worlds and packs: Android offers the app for the four file types from Telegram, Files
    and Downloads, and not for images, zip, PDF or MP4 files.
- Mouse and keyboard: tested on the ROG Phone 8 with a virtual USB mouse and keyboard (Android's `hid`
  command), not with real ones. In a world: turning without end, breaking, placing, the wheel both
  ways, W/A/S/D, jumping, flying, number keys, the inventory. Also menus, chat, touch and mouse in
  turn, unplugging with a button down, and leaving the app and coming back. The touchpad code only ran
  in `mouse_input_test`. In the inventory a step of the wheel scrolls about 7 pixels, and E does not
  close it, only Esc.
- Leaving while it starts: on the ROG Phone 8, Home at every 0.2 s of the first 6 seconds and back,
  and starts behind the lock screen, without a crash or an "isn't responding". Before, Home from 2.2
  to 2.6 s and starts behind the lock screen with the screen on crashed. A game started that way went
  on loading after the phone was unlocked; it was closed before its menu came up.
- The keyboard retry (`HiddenTextInput`) comes from reading the game's code. The fault was not
  reproduced on an affected phone.
- First launch after each install or update spends a few seconds importing the bundled game; the
  game's data directory (worlds, options) is kept.
- Xbox Live sign-in does not complete yet. The Microsoft login works, and Xbox Live accepts the
  account's ticket (`user.auth.xboxlive.com`). It then answers the game's request for a device token
  with HTTP 400 (`device.auth.xboxlive.com`), and the game shows "An error occurred". The game asks
  for that token with the account's ticket (`AuthMethod` `RPS`), which the service no longer takes:
  a correctly signed request with a made-up ticket gets the same 400 as a method that does not
  exist, a badly signed one gets 403, and the user service answers 401 to the same ticket.
- Untested: multiplayer and Realms, the Store, long sessions. ZettaBridge itself is
  early-stage software.
- Local check: `tests/guest/spinlock_rewrite.c` (4 threads on one byte lock, before and after
  `zbfix`). It used to hang under `zbrun` before the `STREX` fix and now counts exactly at 20M
  increments.
- Phone check of the arm64 fast dispatch: `tests/guest/indirect_dispatch.c`, run under an arm64
  `zbrun` (`ninja -C upstream/ZettaBridge/build/android-arm64 zbrun`, pushed to
  `/data/local/tmp` with the sysroot).
  - It covers ARM and Thumb calls through function pointers, two generated stubs that share one
    table slot, and code rewritten in place followed by `cacheflush`.
  - It passes, and the indirect-call loop runs in 29 ns per iteration instead of 39.5 ns.
- Phone check of the translator: Dynarmic's own tests, pushed to `/data/local/tmp` and run there. Run
  them after any change to the arm64 backend's atomics: a PC under `qemu-aarch64` hides ordering
  faults. To build them (`$NDK` is the NDK's folder):

  ```sh
  cmake -S upstream/ZettaBridge/third_party/dynarmic -B build/dynarmic-tests -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DCMAKE_BUILD_TYPE=Release \
    -DDYNARMIC_TESTS=ON -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON \
    -DDYNARMIC_USE_PRECOMPILED_HEADERS=OFF -DDYNARMIC_WARNINGS_AS_ERRORS=OFF \
    -DCMAKE_CXX_FLAGS="-DFMT_CONSTEVAL=" -DBoost_INCLUDE_DIR="$PWD/.deps/boost-headers"
  ninja -C build/dynarmic-tests dynarmic_tests      # build/dynarmic-tests/tests/dynarmic_tests
  ```
- ZettaBridge's host tests (`tests/host`, built with `ZB_BUILD_TESTS=ON` in WSL): the same 21
  tests fail under WSL1 with and without this project's changes. The causes are environmental:
  Xbyak "code is too big" and symlink loops. The other 32 pass, including the new inline host
  call test and the updated runtime report test. `frame_clock_test`, added later, passes on the
  phone.

Troubleshooting on the phone: **Runtime tools** → the game → *Last run report*. Runtime tools has
no icon or shortcut. It opens from the "could not be started" screen, or with
`adb shell am start -n com.yxrxtskxy.mcpe.arm64/com.zettabridge.launcher.LibraryActivity`. Then
`adb logcat -s zbridge zb-launcher mcpe-arm64 MinecraftPE`. With a debug build
(`BUILD_TYPE=debug sh tools/build_apk.sh`), `adb shell run-as com.yxrxtskxy.mcpe.arm64 cat
files/zb-runtime-report.txt` reads the report directly. For Breadix Client the package is
`com.yxrxtskxy.breadix.arm64` in both.

## Licences

ZettaBridge is source-available under PolyForm Noncommercial 1.0.0 + PolyForm Perimeter 1.0.1:
noncommercial use only, and no competing product. Its licence text is in
`upstream/ZettaBridge/LICENSE`, and covers that directory, this project's changes in it included.
Dynarmic is 0BSD. The AOSP runtime libraries are
Apache-2.0. Minecraft is Mojang's: build this only from a copy of the game you own, and do not
distribute the resulting APK.
- **Cheaper translated code and translation: runs on the phone, speed measured under emulation
  only.** On the phone, new in 1.1.5-arm64.5:
  - The game starts and plays. Without the two ordering fixes it aborted in 5 of 5 launches.
  - Dynarmic's tests pass (133 test cases), with new ones for the inline atomics
    (`test_exclusive_access.cpp`) and for flags and FPSCR (`test_host_flags.cpp`).
  - A lock and allocator stress test passes with 4, 8 and 16 threads. It is not in the repository;
    "atomic between threads" in `test_exclusive_access.cpp` covers the locks, and fails without the
    Thumb fix.

  The speeds, built for arm64 Linux and run with `qemu-aarch64`, old and new translator side by side:

  | | Before | After |
  |---|---|---|
  | Float loop with loads and stores | 88–92 ns | 16–21 ns |
  | `shared_ptr` copy and release (two atomics) | 136–140 ns | 19–23 ns |
  | Compares and branches | 14–15 ns | 11–12 ns |
  | Calls and returns | 28 ns | 28–30 ns |
  | Translating 12,000 blocks of the game's code | 211 µs a block | 162 µs a block |
  | Creating a thread's translator | 175 ms | 3 ms |

  Emulation prices instructions differently from a real CPU, so these show what got cheaper, not
  by how much the frame rate rises. Both translators gave the same result for 4,800 random
  programs. Dynarmic's tests pass, and so do ZettaBridge's host tests that need no sysroot, apart
  from `input_queue_test`, which fails there without these changes too.
