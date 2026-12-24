# Changelog
There are no prebuilt NROs in any release: each release holds the source and the build scripts. You build the NRO
yourself, from your own copy of the game ([docs/HOW_TO_BUILD.md](docs/HOW_TO_BUILD.md)).

## v0.5.1
A fix in the recompiler; it plays as v0.5.0 does.
- **The recompiler finishes a step it stopped short of.** Some data in the game looks like the address of a function
  and points into the middle of a real one. The recompiler takes such false starts back into the function they belong
  to, but it gave up after six rounds, and long chains of them kept a wrong idea of the stack. 145 of the 33,000
  functions come out differently now. No fault in the game is known from it: a check build found it in Chaos Theory.
- **Checked:** six missions played for a short while in a build that compares the recompiler's idea of the stack with
  what happens, without a difference or a crash.
- **For your own builds:** the first build after this update makes all of the game code again. `SCDA_PGO` profiles
  recorded with an older version do not fit the new code: record them again.

## v0.5.0
- **Faster game code.** The recompiler was reworked; it produces the code that limits the frame rate in most places.
  - The game's registers and its floating point stack are plain local variables now, instead of memory written and read
    back around every step. The recompiler follows them through all 33,000 functions of the game and passes on only what
    a function really uses: about 114,000 of 182,000 register saves are gone.
  - On the PC the game's thread takes 10% to 20% less time a frame in the two missions measured (JBA headquarters part 2
    1.98 to 1.79 ms, Kinshasa part 1 1.80 to 1.43 ms). On the Switch it plays noticeably smoother.
- **Snow storms no longer pull the frame rate down as far** (the freighter's deck in the Sea of Okhotsk).
  - Dense snow, smoke and fog are drawn at half the resolution and laid over the picture along the edges of what stands
    in them. A gust of that snow is up to 18 screens of soft sprites over one another. It is on only while a frame
    has that much of them; everything else stays at the full resolution.
  - The game reads the picture's brightness back to adapt the exposure. With the GPU busy the port often had no finished
    copy to give it and stopped everything until the GPU was done; now there always is one.
- **For your own builds:** the first build after this update makes all of the game code again and takes as long as a
  first one. `SCDA_PGO` profiles recorded with an older version do not fit the new code: record them again.
- **For measuring** (Linux): `SCDA_DRAW_PIXELS=n` logs the pixels each draw paints in every nth frame, and
  `SCDA_SOFT=0` turns the half resolution layer off.

## v0.4.10
- **Faster on the Switch, the picture unchanged.** The frame rate still drops in busy scenes; work on it goes on.
  - The game's vector arithmetic runs four lanes at once instead of one after the other (the idea is from the fork
    zeidlerneto1/scda-nx).
  - The lock around the Direct3D calls, taken about 5,000 times a frame, costs far less, and waits for something that
    is free no longer allocate memory.
  - Started from a forwarder that gives it the fourth core, the port uses that core for its smaller threads.
  - Handing a draw's state to the render thread takes less work, and only the shader constants a draw reads go to
    the GPU.
- **Your overclock stays:** the port no longer sets the clocks by default (*CPU Clock* "SYSTEM", `cpu_clock = 0`); it
  put the official ones back after docking, the HOME menu and sleep. A *CPU Clock* saved by an older version stays
  set: choose "SYSTEM" to hand the clocks to your tool.
- **For your own builds:** `SCDA_PGO` (`switch/build.sh`, `cmake/portable.cmake`) optimizes the game code with a profile
  you record on Linux. It is off by default, and no profile is shared: it is made from the game.

## v0.4.9
- **The music sounds clean:** it no longer sounds doubled, a little behind itself, or bouncing, in the main menu and
  in the mission, and the clicks are gone (about 4 a second before, one in 6 seconds at most now). The game streams
  its music through a short looping buffer (48 ms) it refills as it plays:
  - the position it may write from stood inside the 10 ms the mixer reads at a time, so part of each block was the
    music of one loop before;
  - the mixer ran in bursts of 40 ms each time the Switch's sound driver took its next 43 ms, past what the game had
    written; it now moves on with the clock, a block every 10 ms.
  Speech, ambience and cutscenes, which play another way, were clean before and are unchanged.
- **Clocks after the HOME menu and sleep:** the port sets its clocks (and *CPU Clock*) again when the game comes back.
  The system may still put its own back in game; clocks are best set with an overclocking tool's profile (README).
- **Fewer wake-ups:** waiting threads wake a core about 180 times a second instead of 1,400 (sleeps in one go,
  waits that only check every 50 ms when they must, a shorter spin in the frame rate cap). The battery drains the
  same where the game is busy; it is measured in the log with `profiling = true` now.
- **For measuring:** `audio_dump = true` in `scda.toml` writes the mixed sound to `logs/audio.f32`;
  `SCDA_CODE_OPT="-O3 -flto=auto"` builds the game code with link time optimization (not the default).
- README: the to-do list has the measured state of the performance and battery work.

## v0.4.8
- **Faster on the Switch, the picture unchanged:** about 6% less frame time at a fixed spot (JBA headquarters part 1,
  standing, 939 draws a frame: 42.7 to 40.2 ms), from measuring where the time goes on the console:
  - the game code is optimized at `-O3` instead of `-O2` (3.4% of it); `SCDA_CODE_OPT=-O2` builds it as before;
  - the game's thread and the render thread each have a core of their own; they often shared one while another
    stood idle;
  - handing a draw's state to the render thread compares only what was written: the vertex shader constants by
    the registers set, the transforms by their writes (two check builds found every change marked);
  - the render thread makes about 100,000 fewer heap calls a second and measures its time once a batch;
  - files are read and written through their buffers instead of seeking before every call.
- **Clocks:** Nintendo's official clocks for games (CPU 1020, GPU 384 handheld or 768 docked, memory 1331 handheld
  or 1600 docked MHz), set again on docking and undocking. *CPU Clock* (Recomp Settings > Display) picks 1020 to
  1785 MHz. Overclocking stays with tools such as sys-clk; the README gives tested handheld values.
- **Max Frame Rate on the Switch:** 30 or 60.
- **Performance measurements:** `profiling = true` in `scda.toml` logs the frame time, the threads and their cores,
  where the time goes (a sampling profiler, `logs/profile.txt`), file and heap activity, without the full log.
- README: clocks and overclocking, and a to-do list.

## v0.4.7
- **Aiming on the Switch turns as fast on a diagonal as straight along an axis.** The game cuts a dead zone off each
  stick axis, made for the Xbox's sticks; on the Switch's round sticks that made the camera fast only straight left,
  right, up and down and slow in between. The right stick now has a round dead zone (0.15, or the *Deadzone*
  setting) and turns as far as it is pushed in every direction. The left stick and Windows are as they were.

## v0.4.6
- **Sharper picture on the Switch:** *Render Resolution* (Recomp Settings > Display) now works in the Vulkan
  renderer. The game is drawn at that share of the output's height: at 100% (the default) 960x720 at 720p and
  1440x1080 at 1080p, instead of the Xbox's 640x480 stretched up. Text and edges are no longer blurry. About 67%
  at 720p gives the old 640x480. The shadow map stays at the console's 512x512.
- **SMAA on the Switch:** the *SMAA* setting smooths edges in the Vulkan renderer too. It costs frame rate on the
  Switch, as does anisotropic filtering; both are off by default.
- **Fewer stalls while a level starts:** the game reads a small surface back every frame then, and each read waited
  for the GPU (up to 170 ms at a time). A finished copy is now ready for it instead.
- **Gyro:** *Invert gyro X axis* (on by default on the Switch, where turning right turned the view left).
  *Calibrate gyro* no longer leaves the gyro dead: it now measures in the menu too, and gives up after 10 seconds
  if the console is not lying still.
- No more false "out of GPU memory" errors in the log.

## v0.4.5
- **Gyro aiming on the Switch:** the Joy-Con (handheld or as a pair) and the Pro Controller turn the view by their
  motion sensors. Off by default: Recomp Settings > Controller > Gyro > Gyro Aiming. *Gyro only while aiming* (on by
  default) lets it turn the view only with the weapon raised or through the sniper scope, the camera stays on the
  right stick otherwise. Sensitivity, axis and calibration as on Windows.
- **Switch button layout:** *Use Switch button layout for A/B* and *... for X/Y* (Recomp Settings > General, both on
  by default) make the face buttons work by their labels: A confirms and B goes back, in the game and every menu.
- **Changing between 720p and 1080p works:** it flickered wildly without changing size, the swap chain being rebuilt
  every frame at the window's old size.
- **Versus is gone from the main menu on the Switch:** it is another program, with no NRO on the Switch.
- **Settings that did nothing on the Switch are gone:** MSAA, shader model 3.0 with HDR rendering and tone mapping,
  the soft shadow filter, ambient occlusion, HDR output, display mode and monitor (the Switch is always full
  screen), the mouse and keyboard page, and the gyro button rows (they name buttons its controllers have not). They
  stay on Windows, where its renderer draws them.
- CI runs on `main` and on pull requests into it only; work goes on in `dev`.

## v0.4.1
- **The shadow calibration in the game's settings works.** The slider sets the game's gamma ramp, which the port
  dropped so far; it is now applied to every frame, as on the Xbox, before the port's own brightness and contrast
  (tested on a Switch V1).
- **Earlier NROs are kept:** a build moves the `scda.nro` it replaces to `BAK/scda_v<version>.nro` beside the
  `switch` folder (so it does not end up on the SD card), instead of overwriting it.
- **The NRO carries its release:** the Homebrew Menu shows the version (0.4.1) instead of 0.1.0, from the version in
  `CMakeLists.txt`; the release workflow checks that a new tag matches it.

## v0.4.0
- **Quitting the game no longer crashes the Switch.** Exit in the main menu now leaves the way a relaunch does (the
  game's threads paused, the GPU, audio and network services closed in order) and returns to the HOME menu instead
  of crashing (tested on a Switch V1). The same goes for the game's own shutdown calls.
- **CI without the game:** every push and pull request compiles the Linux port (Vulkan, OpenGL and null renderers)
  and the Switch port, checks the shell scripts, and runs `build-nro-windows.bat` on a real Windows runner up to
  the point where it needs Docker. Nothing is linked and no NRO is made: the one header from the game the sources
  include, `image_symbols.h`, is made from `config/scda_v2.toml` (`tools/ci/`, `SCDA_CHECK_ONLY`).
- `SCDA_NO_PAUSE=1` makes `build-nro-windows.bat` close at once instead of waiting for Enter.
- **Windows is still only partly tested:** CI starts the script on Windows, but a full build with Docker Desktop on
  a real Windows PC has not been done yet.

## v0.3.0
**Note: Windows has not been tested yet.** `build-nro-windows.bat` was written for Windows 10 and 11 but has not been
run on a real Windows PC: in the test VM, Docker Desktop could not start (nested Hyper-V). Only the Linux builders
were run from start to finish. If you try it on Windows, please report how it went in an issue.

- **Windows builder:** `build-nro-windows.bat`. Double-click it and choose your game's `.iso`, or drag the `.iso` or
  the extracted disc onto it. It needs only Docker Desktop, starts it if needed, builds the NRO and opens the finished
  SD card folder.
- **The build scripts come with each release.** `build-nro-windows.bat`, `build-nro-docker.sh` and a short
  `HOW_TO_BUILD.md` are attached to the release, so you do not need git or the whole repository to build.
- **The builder stays up to date:** both scripts fetch the newest builder image each run, and keep using the one
  already downloaded when you are offline.
- **An icon beside the script:** an `icon.jpg` next to the script is used for the Homebrew Menu.
- **Copying an extracted disc** into the build no longer copies owners or permissions, which Windows folders do not take.
- **A step-by-step guide for Windows and Linux** in the README and in [docs/HOW_TO_BUILD.md](docs/HOW_TO_BUILD.md).

## v0.2.1
The first public release of the Switch port.
- **Nintendo Switch port** (libnx homebrew) of the SCDA-XBERecomp static recompilation, rendering through Vulkan on
  mesa-switch's NVK. It runs on Linux as well, which serves as its test bed.
- **Shader cache on the SD card** (`shaders.vkb`): shaders are built once while you play and load at once from then on.
- **Audio crackling fixed:** a larger audio buffer on the Switch.
- **Logging is off by default:** `logging = true` in `sdmc:/switch/scda/scda.toml` writes the full log to `logs/`.
  A crash still writes `crash.txt`.
- **Builders:** `build-nro-docker.sh` builds with Docker on any Linux. `build-nro.sh` builds natively on Arch Linux in
  one command. The README also has the manual steps.
- **Homebrew Menu icon:** a JPEG you provide yourself. It is never part of the repository.
- **[PORTING_GUIDE.md](PORTING_GUIDE.md):** what porting it took, and the traps found on the way.
- **Tested** only the single player campaign, on a first-model Switch (V1), handheld, with a light overclock.
