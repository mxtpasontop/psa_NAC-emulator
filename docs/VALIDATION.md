# Validated checkpoint

The local firmware integration was exercised on Windows x64 on 2026-11-15
with Python 3.15.1 and QEMU 11.1.0. The firmware was Continental NAC Wave 4
`44.07.33.32_NAC-r0`, update ID `001315031692686757`.

QEMU used its `sabrelite` board, one emulated Cortex-A9 core, 1 GiB of RAM and
`-accel tcg,thread=multi`. No hardware virtualization was used.

## Observed results

- The original Linux 3.10.53 kernel and initramfs reached a serial shell.
- A guest command returned `NAC_TCG_SHELL_OK`.
- The merged eMMC filesystem mounted as ext4 through a disposable SD snapshot.
- The original filesystem's BusyBox executed successfully inside the guest.
- A helper constructed and destroyed a real `QGuiApplication` using the
  firmware's Qt 5.5 offscreen plugin and returned `QT_PROBE_OK`.
- The unmodified `UIFwkMasterProcess` started with a diagnostic console-logging
  backend and logged that it was creating its master object.

The successful UI diagnostic reported:

```json
{
  "software_emulation": true,
  "shell_verified": true,
  "rootfs_verified": true,
  "qt_offscreen_verified": true,
  "hmi_master_started": true,
  "graphics_probe_complete": true,
  "rendered_frame_verified": false,
  "exit_code": 0
}
```

The user independently repeated the UI probe and observed the same startup
checkpoint. Raw transcripts, addresses, extracted binaries and analysis
databases remain local and are excluded from Git.

## Software graphics checkpoint

The optional `--render-probe` was also exercised under the same TCG-only VM.
Debian's checksum-pinned Mesa 13.0.6 overlay loaded against the firmware's
original glibc 2.18. A private Xvfb server supplied an X11 display because this
Debian Mesa build does not enable its surfaceless platform.

Observed output included:

```text
EGL_INITIALIZED=1.4
GL_RENDERER=Gallium 0.4 on softpipe
GL_VERSION=OpenGL ES 3.0 Mesa 13.0.6
GL_PIXEL=32,128,223,255 ERROR=0x0
NAC_SOFTWARE_GLES_OK
NAC_QT_PBUFFER_CREATED=800x480
NAC_QT_GL_CONTEXT_CURRENT
QT_GL_RENDERER=Gallium 0.4 on softpipe
QT_GL_ERROR=0x0 QT_RED=255,0,0 QT_GREEN=0,255,0
NAC_QT_SOFTWARE_PAINT_OK
```

The second part used the firmware's original Qt 5.5 `minimalegl` platform and
OpenGL paint engine. The opt-in EGL adapter translated its null native window
into a genuine Mesa pbuffer. `QPainter` drew a dark blue background, cyan bar,
red rectangle and green rectangle. Guest-side GL readback verified sample
pixels in all four regions before exporting the complete framebuffer.
The host validated the compressed PPM transfer and wrote an 800×480 PNG, which
was visually inspected. This was a project-authored diagnostic scene.

The successful render report had `software_gles_verified`,
`qt_software_paint_verified` and `rendered_frame_verified` set to `true`,
`frame_kind` set to `qt_paint_test_scene`, and `hmi_frame_verified` set to `false`.
On Windows with QEMU `11.0.0` (`v11.0.0-12122-ga4bb4b10c9`), a Wave 4
`44.07.33.32_NAC-r0` run with `--render-probe --seconds 120 --command-timeout 240`
also passed the Qt Quick check. The original Qt 5.5 QML engine rendered text and
rectangles into the Mesa pbuffer. The host verified the background, both
rectangle colors, and white text pixels, then exported the 800×480 frame. The
report recorded `qt_quick_frame_verified: true` and `swap_capture_verified: true`.

The render probe's root filesystem is writable only inside QEMU's disposable
snapshot; the backing image stays unchanged. The previous offscreen/HMI probe
continues to use a read-only root filesystem and a separate initramfs.

The final device tree also disables the original bus-frequency device after
an intermittent boot hang was observed during its DDR low-power transition.
Both the original Qt/HMI startup probe and the new renderer probe passed with
that adaptation. The backing SD image's SHA-256 still matched its preparation
manifest after the writable-snapshot graphics checks.

## Native service startup checkpoint

The longer `--hmi-probe --observe-seconds 90` mode was exercised with the same
firmware, original kernel and TCG-only VM. Unlike the quick UI smoke test, it
continues beyond the master-creation message. It uses the original framework
plugin paths and starts the original DLT daemon, Node State Manager,
`ApplicationFwkCore` and HMI master against a private guest D-Bus daemon.
The eMMC root filesystem remains mounted read-only. `/var`, `/Data`, `/media`,
`/tmp`, `/run` and `/dev/shm` are temporary filesystems.

Observed results included:

- The original Qt offscreen application probe completed.
- The master created `shared.hmicommon.syshmi.ovip` settings shared memory.
- The original NSM registered `org.genivi.NodeStateManager`.
- The original application framework registered its execution-control,
  content-broker and profile-management services.
- The original HMI master registered `org.ovip.uifwk` and its lifecycle service.
- The master remained alive at collection time.
- The registered HMI service answered a D-Bus peer ping.

The service registrations were read from D-Bus's live name inventory, not
inferred from a startup log. Some native constructor and initialization messages
were absent; report fields with `message_observed` describe log capture only.
The read-only D-Bus ping returned successfully and is reported separately as
`hmi_bus_ping_verified`.
No HMI screen was rendered by this mode.

A repeated quick UI probe exceeded the old 60-second command budget during
cold Qt library loading. Firmware probes now default to a 180-second command
budget, and an explicit `--command-timeout` is respected. The initial shell
timeout and the subsequent host observation window remain separate controls.
The quick UI probe passed when repeated with the larger command budget.

Starting the OEM DLT daemon without a watchdog interval produced repeated
`Failed to read timer_wd; Bad file descriptor` warnings. Supplying
`WATCHDOG_USEC=20000000` removed those warnings in the repeated run. This matches
the watchdog timer setup in the [upstream DLT source](https://github.com/COVESA/dlt-daemon/blob/v2.17.0/src/daemon/dlt-daemon.c).
The probe supplies the interval only; it does not implement or acknowledge a
systemd watchdog.

Missing vehicle persistence data and zone-monitor state remain visible in the
master's native logs. Public service registration is a startup milestone, not
proof that the complete HMI, its applications or vehicle functions are ready.

## Display capture under TCG

The render probe reads the presentation surface during `eglSwapBuffers`.
Its 800×480 capture matched the firmware Qt paint test's direct readback
byte for byte. The test also verified restoration of the GL framebuffer and
pixel pack settings after capture.

In the native display probe, the firmware Surface Manager supplied zone shared
memory and the HMI master attached to it. The native
`HMIInternalApplication` loaded Qt Quick groups and presented a solid black
surface before crashing in its Internet group plugin. Omitting that plugin
from the disposable snapshot advanced startup to text layout.

The firmware's fontconfig code dereferenced a null native interface in the
`minimalegl` platform. The display probe supplies the firmware Qt library's
default native interface when that platform returns null. With this fallback
the application passed text construction and continued into time and settings
QML. The capture in that run was still solid black.

A local run with the shared Pixel theme assets gave the same black capture.
It verified that the original display application created its EGL surface,
used the native-interface fallback and selected the Pixel theme. The logs
still report missing vehicle configuration and DateTimeService. The capture
is an individual application's surface. The full display depends on the
firmware's compositor and lifecycle.

A Wave 4 run with `prepare_render.py --pixel-startup` and
`--hmi-display-probe --display-on --observe-seconds 150` saved two native 800×480
frames. The first showed the Peugeot welcome screen. The guest Node State
Manager then accepted the simulated `ProductLcSession` display-on transition,
and the later capture showed the loading panel. The HMI recorded the same
black-panel request value after the transition. Main-menu startup and touch
input remain pending.

A separate run started the firmware Settings application with its original
QML import and plugin paths. A profile-picture persistence lookup failed before
the process exited with status 139. The published Wave 4 persistence client
source defines its return code `-32` as `EPERS_NOT_INITIALIZED`. The published
build recipe is `0.8.0-r45`, and the tested firmware contains `0.8.0-r46`.
The published initialization path registers with the Persistence Administration
Service. The stock systemd unit runs that service from `/usr/bin/pers_admin_svc`,
and the headless probe supplies a temporary `/Data` tree. Starting the native
service alongside the HMI registered `org.genivi.persistence.admin` on the
private bus, but Settings still returned `-32` during its file lookup.
[Peugeot Wave 4 OSS catalog](https://www.peugeot.com/fr/oss-source-codes.html#nac1)

The published service source registers with Node State Manager as a shutdown
client right after claiming its bus name, and exits if that fails. A standalone
`pclInitLibrary` probe returned `-36` (registration failure) when the service
started first, and `0` once NSM owned `org.genivi.NodeStateManager` before the
service started. The HMI startup script now waits for NSM, then starts
`pers_admin_svc` and waits for `org.genivi.persistence.admin`.

On 2026-12-09, with QEMU `11.1.0` and that order, the run
`native-settings-nsm-first` reported both services ready. Settings passed the
earlier profile-picture lookup without `-32` and did not crash. It loaded its
configuration, ambiance and carline (`K0_VP_L1`) and was still running when the
observation ended, waiting for `DispMgrServices`. The display probe in that run
did not simulate display-on, and its capture was the welcome screen.

### Native main screen (Radio) after display-on

With display-on simulated but no other change, the HMI stayed on the
`ONOFF_0017_ModuleIsCharging` loading panel
(`logs/screenshots/native-loading-panel.png`). The master's own debug output
stopped partway through its constructor. While the master connects to
AppFwk services, `libModuleTracer` installs a Qt message handler that forwards
to DLT, and the master never registers that DLT application. The opt-in
diagnostic preload `guest-src/qt_log_keep.c` keeps the first (console) handler
for the master process only. With it, the master log showed this sequence:

- The master could not read the `LastAppId` persistence key. It fell back to the
  factory last-user-context (LUC) application, `ovip-sys-radio-app.service`.
- At display-on, `HMIMaster::sltLucTimedOut` fired. No fallback application was
  available, so the master logged `FallbackLUCApplication could not be asked to
  show!` and the internal application completed its runup.
- `HMIMaster::notifyAlive` ignores alive reports once runup is complete, as the
  disassembly of `libHMIMasterLib.so` shows. RadioApp, started after display-on,
  registered and reported alive, but was never asked to show its main screen.

On a real unit, systemd starts the LUC application before display-on. The
overlay `guest/overlays/main-screen` reproduces that order:

1. It waits for the welcome frame.
2. It starts the native `RadioApp`, using the environment from its unit file and
   the capture bridge.
3. It waits until the master logs Radio's alive report.
4. It starts `HMISystemApplication`.
5. It sends the NSM display-on request.

Run it with:

```
python tools/run_overlay.py guest/overlays/main-screen native-main-screen --hmi-display-probe --display-on --seconds 120 --command-timeout 300 --observe-seconds 900 --name native-main-screen
```

The overlay also enables a verbose DLT capture (the firmware's `dlt-daemon` and
`dlt-receive`). The collector returns every native log, the decoded DLT trace
and the bus-name owners as `logs/<name>-bundle.tar.gz`.

On 2026-12-09, in run `main-screen-luc-early`, the master logged:

- `notifyAlive( "ovip-sys-radio-app.service" ) … LUCDelayed = true`
- `LUC delay start`
- `startLUCApp()`
- `ClientBroker::notifyShowMainScreenApplication( "ovip-sys-radio-app.service" , 1 )`
- `sltMainScreenActive( "ovip-sys-radio-app.service" )`

RadioApp's own surface rendered the native Radio main screen at 800×480: the
Band panel and the OPTIONS / Frequency / Presets / List / SOURCES bar
(`logs/screenshots/native-main-screen.png`). The frequency area is empty because
no tuner service is present. A second run, `native-main-screen`, started from
the tracked overlay with `tools/run_overlay.py`. It logged the same handover and
rendered the same main screen.

Each application renders into its own captured pbuffer, and no compositor is
emulated. The status line drawn by the internal application is therefore not
part of the image. The internal application's last captured frame remains the
welcome screen.

### Live session with touch input

`tools/live.py` boots the main-screen recipe with a live flag, then serves a
local page at `http://127.0.0.1:8765/` (127.0.0.1 only). It works as follows:

- **Touch devices.** The guest loads the firmware's own `evdev.ko` and
  `uinput.ko`. `nac-touchd` (`guest-src/touchd.c`) creates one virtual
  multitouch screen per native app. Each app reads its device through Qt's
  `evdevtouch` plugin (`QT_QPA_GENERIC_PLUGINS`).
- **Frames.** The EGL bridge publishes every presented frame as RGBA when
  `NAC_EGL_LIVE` is set. `guest/live.sh` streams new frames over the serial
  console and passes touch lines from the host to `nac-touchd`.
- **Viewer.** The page stacks the app surfaces with the most recently updated
  one on top. Mouse presses, drags and releases become touches for the topmost
  app; a manual target selector is also available. Log buttons fetch the tail
  of a native log into the page.

The firmware's icon images were missing from the guest. The image providers
failed for `image://icontactile/...` and `image://ambiance/...`, so icon buttons
such as Back had no image. The encrypted `ui-pixel-wvga.tar.gz` parts can now be
decrypted without the OpenSSL command-line tool:

- `tools/smime_decrypt.py` calls the CMS functions of QEMU's bundled
  `libcrypto-3-x64.dll`.
- Its output matched the earlier OpenSSL extraction (`Starting.png`, identical
  bytes).
- `prepare_render.py --pixel-universe` packages the Pixel icons, ambiances and
  `carline_1` with hard links kept: 13,658 files and 19,107 links, 50.6 MB
  unpacked.

Results, verified on 2026-12-09 and 2026-12-10 (runs `live-test`, `live-icons`,
`live-zones`):

- Radio's main screen rendered with its icons, ambiance background, seek arrows
  and tuning scale (`logs/screenshots/native-main-screen-icons.png`).
- A tap on **List** opened the native RADIO STATIONS page
  (`logs/screenshots/native-radio-stations-touch.png`).
- A tap on its Back arrow returned to the main screen.

Not working yet:

- **Switching between apps.** OPTIONS raises `INFO_SOFT_KEY_MEDIA_SECONDARY`. The
  master's `Launcher::skBoost` then asks systemd to `StartUnit
  luc@sk-boost-media.service`, which on a unit runs `luc-client.sh` and starts
  `ovip-sys-media-app.service`. No systemd runs on the private bus, so nothing
  starts.
- **Secondary windows.** Each zone surface is a separate Qt window. `minimalegl`
  gives every window in a process one shared surface, so secondary windows do
  not appear: the internal app's status line, loading panels and popups.

## App switching and per-window compositing

Run `live-windows10` (`tools/live.py --name live-windows10`, 1 emulated core)
fixed both gaps above:

- **Per-window surfaces.** `libNacEglBridge.so` gives each `QWindow` its own
  pbuffer and publishes it as `/tmp/nac-live/<app>.<id>.w`. Zone, priority and
  position come from the zone framework's own `GS:` and
  `SurfaceUser::setPosition` log lines (`console_logger.c`). The host
  composites the stack by zone, priority and show order. Radio's main screen
  in zone 0 shows with the internal app's status bar (zone 5, 800x55) above it
  (`logs/screenshots/native-main-screen-statusbar.png`).
- **systemd stand-in.** `nac-unitd` owns `org.freedesktop.systemd1` on the
  private bus and answers `StartUnit`. `guest/unit-start.sh` resolves the
  `luc@<config>` file and starts the listed apps from their unit files. A tap
  on OPTIONS raised `INFO_SOFT_KEY_MEDIA_SECONDARY`. That started
  `ovip-sys-media-app.service`, which drew its native RADIO-MEDIA OPTIONS panel
  (`MEDIA_0006`, zone 1) as a separate window
  (`logs/screenshots/native-media-options-panel.png`).

Firmware timeouts that assume real hardware speed had to be scaled:

| Timeout | Effect under TCG | Change |
|---|---|---|
| DistriDog client check-in, 20 s | Radio's watchdog killed the internal app (SIGABRT) in every run since the main screen first appeared | Bridge `kill()` hook refuses kills issued from `libZoneManagement` (EPERM) |
| `DistriDog::start(20000)` first-frame deadline | Radio's main screen drew one frame, then `ZoneManager::align()` hid it | Bridge hook raises the deadline to `NAC_DISTRIDOG_MS` (default 600000) |
| Master LUC timeout, `QTimer::start(100000)` in `sltBlackPanelRequest` | `sltLucTimedOut` showed the loading panel over Radio | `libNacMasterTiming.so` (overlay flag `luc-timeout`) raises it to 30 min |

The bridge now links `libc`/`libdl`. Without them, a preloaded `/bin/sh` failed
with `undefined symbol: dladdr`.

`-smp 4` makes the guest clock run about 18 times faster than real time under
multi-threaded TCG. In 853 s of wall time it logged 13020 s and 32 RCU stall
reports, and firmware timers fired early. The live tool therefore defaults to
one core.

Remaining in this run: the options panel closes itself through
`ScreenManagerPrivate::sltShownTimeoutExpired`. Its 60 s auto-close timer
expired while the panel was still being created and rendered.

## Limits of these results

The quick UI probe stops the HMI process at an early initialization checkpoint.
The longer probe observes native service startup. These tests
do not demonstrate a fully initialized HMI, complete
systemd startup, navigation, audio, vehicle communication or real hardware
compatibility. Winston's Vivante output plugin still requires `/dev/galcore`.
Missing persistence keys and vehicle services remain unresolved.

The source-only tests in `tests/` validate parser and packaging behavior. They
do not substitute for these firmware integration checks.

## Emulated LCD controller (QEMU's own display window)

Run `qemu-display2` (`live.py --qemu-display`), 2026-12-10:

- `tools/build_qemu_fb.sh` builds QEMU 11.1.0 with `patches/qemu-11.1.0-imx6-lcdif.patch`, which adds QEMU's `imx6ul-lcdif` model to the i.MX6 SoC at 0x02400000 (IPU1 sync IRQ). `info mtree` shows `imx6ul-lcdif` there. Build: 13.5 min in portable MSYS2 UCRT64 (no plugins; short TMP dir and `subst` drive for the 260-character path limit; configure's qemu-bundle symlink step skipped; SDL3.dll bundled for sdl2-compat).
- `images/board-lcdif.dtb` (`tools/dtb.py --lcdif`) adds a `fsl,imx28-lcdif` node with an 800x480 timing. The guest kernel logs `mxsfb 2400000.lcdif: initialized`, and `/dev/fb0` appears.
- `nac-fbcompd` composites the published app windows into /dev/fb0: `NAC_FBCOMPD_READY=800x480 line=3200 red=16`, then e.g. `NAC_FBCOMPD_FRAME=140 layers=4 hmi.2.w:on:z-2 hmi.1.w:off:z6 hmi.3.w:on:z5 radio.1.w:on:z0`.
- QEMU's SDL window shows the native Radio main screen with the status bar: `logs/screenshots/qemu-window-radio.png` (screen capture of the window, 800x480). It matches the host composite.
- Touch in QEMU's window is not wired yet (the board has no emulated touchscreen); use the browser view or the Win32 window for input.

Profiling (`--profile`, HMI process, per 20 frames): softpipe ≈112 s CPU, draw ≈35%, publish ≈17%, the rest Qt/QML. llvmpipe has the same ratios and a slower start (413 s vs 216 s for the first 20 frames). GPU forwarding could save at most about half the per-frame CPU.

### Touch in QEMU's window, screen and clock timeouts (run qemu-touch3)

- `--qemu-display` now gives QEMU a `usb-tablet` (an absolute pointer, so QEMU's window never grabs the mouse). `tools/qemu_touch.py` runs a low-level mouse hook in a helper process (Windows drops slow hooks, and live.py's threads hold the GIL) and maps clicks on QEMU's client area to guest touches; coordinates are mapped on a per-monitor-DPI-aware thread because hook points are physical pixels (125% scaling here). Hook mapping is verified with a stand-in session ((400,100) maps to (400,100)). Not yet verified end to end: synthetic test clicks could not bring QEMU's window to the front (Windows foreground lock) and landed on another window.
- The same tap through the touch API opened Media from Radio's OPTIONS.
- `egl_bridge.c` hooks `ScreenInformation::setTimeout`: Media's popups registered with 60000 now get `NAC_SCREEN_TIMEOUT_MS` (default 300000): `NAC_SCREEN_TIMEOUT_SCALED=300000 (firmware 60000)`, `updateAutoCloseTimer(): Timer for screen MEDIA_0006SkinLogic.qml started with interval 300000`. The options panel still closes: `ScreenManagerPrivate::sltShownTimeoutExpired` fires while the screen is still SHOWING, so a separate show deadline remains.
- `egl_bridge.c` hooks `QTimer::start(5000)` from the status bar clock (TimeGroup) and the standby clock (CTimeHandler): `NAC_CLOCK_TICK_SCALED=60000 (firmware 5000)` twice. The status bar (hmi.3) still re-renders (48 to 139 frames in about 15 minutes), so these ticks are not the main redraw trigger.

### Options panel stays open (run dirty2)

Even with a 300 s auto-close the panel closed within a few minutes of a TCG run (the timer that fired was the auto-close timer; why it fired early is not known). `NAC_SCREEN_TIMEOUT_MS` now defaults to 0, the firmware's "no timeout" value, so no auto-close timer is created for app popups of 10 s or more: `NAC_SCREEN_TIMEOUT_SCALED=0 (firmware 60000)`. RADIO-MEDIA OPTIONS (media.2, zone 1) was still shown 6+ minutes after opening: `logs/screenshots/native-media-options-panel-stays.png`.

## Guest clock fix: GPT at the vendor kernel's 3 MHz (run clockfix1)

The guest clock ran many times faster than real time. Under stock QEMU the boot log's kernel time ran about 96x wall time during early boot; in a live run the internal app's 60 s clock tick arrived every ~4.6 s of wall time (about 13x), and CLOCK_MONOTONIC once jumped 85 minutes in a 20-minute run. Cause (`-trace imx_gpt_set_freq,imx_gpt_write`): the vendor kernel writes GPT `CR <- 0x289` (clock source 2, ipg_clk_highfreq, prescaler 0), which QEMU runs at 66 MHz, while the kernel takes the rate as 3 MHz (`sched_clock: 32 bits at 3000kHz`; its boot check `GPT::CR/PR ... expected = 00000349` shows it expects the bootloader's 24 MHz/8 setup). Every guest timer fired 20x+ too often, which (a) swamped the guest with timer interrupts, (b) made firmware timeouts expire early, and (c) made the status bar's minute clock re-render continuously.

`patches/qemu-11.1.0-imx6-lcdif.patch` now maps the i.MX6 GPT's clock source 2 to the 3 MHz reference/8 clock. `tools/qemu_path.py` makes `run.py` and `live.py` use `tools/qemu-fb` when it exists (a warning names the clock problem otherwise).

- Boot probe: kernel/wall ratio 1.22 with the patched build vs 96.5 with stock QEMU over the same stretch of boot.
- Live run `clockfix1` (`--qemu-display --profile`): Radio's main screen visible 3.5 minutes after start (about 10 minutes before). The status bar drew 6 frames in about 8 minutes (40+ before), so no NAC_PROF interval completed.
- Tapping OPTIONS showed RADIO-MEDIA OPTIONS 55 s later, including Media's cold start (about 4 minutes before); the panel's back arrow closed it in 6 s. `logs/screenshots/clockfix-radio.png`, `logs/screenshots/clockfix-options.png` (icons still loading).
- The earlier "-smp 4 makes the clock 18x fast" observation was this bug, not SMP.
- `--smp 4` with the fixed clock (run `smp4-clockfix`): 4 processors, no RCU stalls, clock at 3 MHz. Radio after 3.0 minutes (3.5 with one core); OPTIONS showed the panel after 30 s (55 s) and the back arrow closed it in 4 s (6 s). `live.py` now defaults to `--smp 4`.

## Hardware keys, home menu, Phone, SOURCES (runs survey1, keys1, keys2)

- `guest-src/key.c` (`nac-key`): sends the master's input commands over D-Bus as the car's keys do: `org.ovip.uifwk /Public/Broker org.ovip.uifwk.clientbroker.sltForceInputNotification(v client, i descriptor)`, client = the internal app's broker id `-<pid>-1` (a variant holding `(s)`, which dbus-send cannot build), descriptor = `0x10000 | flux<<8 | press`. `live.sh` takes `k <descriptor>`; `live.py` has `POST /key {"key": name}` and key buttons (Menu, Radio-Media, Navigation, Telephone, Settings, Apps, Driving, Climate). `tools/ui_tap.py` taps or presses keys through the HTTP API and records layer changes and a screenshot.
- Menu (`INFO_SOFT_KEY_OPEN_CAROUSEL_APPLICATION`, 108549) opens the native home menu (Music, Navigation, Climate, Phone, Applications, Vehicle): `logs/screenshots/keys-01-menu.png`.
- Menu > Phone started PhoneApplication (and ConnectivityApplication) via `luc@sk-boost-phone`; its main screen shows "No phone connected": `logs/screenshots/keys-02-phone.png`.
- Menu > Applications starts InternetApplication; its screen shows only OPTIONS so far (`keys-03-apps.png`).
- `unit-start.sh` now applies each unit's `Environment=` and `WorkingDirectory=` (Climate/Drive need `QML2_IMPORT_PATH=.../Wave2`, Settings the HLS plugin path) and maps hard keys without a luc config (HK0 climate, HK2 drive, HK4 internet, HK5 settings, HK6 phone) to their application units; on the unit those apps are already running.
- Vehicle and Climate start their apps, which crash at start-up (Drive: `CHMIPASAdaptor` constructor, null pointer; Climate: before HMIUtils' handler). The bridge now installs its SIGSEGV report at load time so early crashes report PC/LR too.
- SOURCES from a cold start: the master's Launcher showed "Please wait" (zone 1) while AudioApp started, then re-fired the cached key; AUDIO_0009 (zone 2) was refused (`PriorityRules::whatIf( 1 , 2 ): IGNORE`) and the panel stayed. `master_timing.c` now hooks `Launcher::sgnInputCommand(int)` and emits `sgnCloseLoadingPanel` (PleaseWait, TryAgain) when the cached key is re-fired. With it (keys2) the native SOURCES screen appears from a cold start: `logs/screenshots/keys2-01-sources.png`.
- Short screen timeouts (< 10 s) set by apps are multiplied by `NAC_SCREEN_SHORT_FACTOR` (default 10): the 7 s source list closed as soon as it had rendered.

## Settings, Climate; SensorFramework stand-in (runs keys2, keys3)

- Settings (Settings key, `luc@Z0-boost-settings`) crashed at start-up in `logger::LogBuffer::operator<<(char*)` (strlen of 0x1). `CPersistence::CKey::getFilePath(char**, unsigned*, int*)` (libHMIUtils) logs `*path` even when the lookup fails, and `UserProfiles::CProfileConfiguration` (libSettingsHMILib) passes uninitialised stack slots for the profile pictures; the emulator has no persistence file storage (pathHandle -6). The bridge now clears the outputs before the real call (the logger skips NULL). With it the native Settings/profile screen appears: `logs/screenshots/keys3-03-settings.png`.
- Drive and Climate check once in their logic constructor that `com.contiautomotive.sensor` (SensorFramework, needs gyro/CAN/GNSS) is on the system bus (`SensorFwkRegistry::isSensorServiceActive` → `ServiceWatcher::isAlive`); otherwise their `S<App>AppLogicIF` table stays NULL and the HMI crashes (Drive: `CHMIPASAdaptor` ctor). `guest-src/sensord.c` (`nac-sensord`, started by `hmi-start.sh`) owns the name and answers `com.contiautomotive.sensor.ISensorServer` with empty/zero results. Climate now shows its native screen (temperature slider, OFF): `logs/screenshots/keys3-04-climate.png`.
- Drive then crashed in its MMS data provider, which reads the first `getSignals()` entry without checking for an empty list; sensord now answers `getSignals`/`getHistory` with one `(id, 0, 8 zero bytes)` entry per requested id.

## Vehicle (Drive), Applications grid, Navigation start (run keys4, keys5)

- Drive's SensorFwk client asks `com.contiautomotive.sensor.ISensorConnection.getSockAddress` and makes its `ISensorServer` calls over a D-Bus peer-to-peer connection to that address (`QDBusConnection::connectToPeer`); with no peer it returned empty signal lists and `MmsDataProviderBusinessAppImpl` read element 0 (fault 0x8). `nac-sensord` now listens on `unix:abstract=ovip-SensorServer1`, returns it from `getSockAddress`, and answers peers; `getSignals(ai)` returns one `(id, 0, 8 zero bytes)` per id. The native Vehicle screen (Driving functions / Vehicle settings, Vehicle check) appears: `logs/screenshots/keys5-01-drive.png`.
- Applications (InternetApplication): the grid binds `InternetApi.features.<x>.available/.enabled`, fed on the unit by CarPlayQtService, MirrorLinkDataService and coding keys. The bridge hooks `InternetApiFeature::available()/enabled()` for the feature types in `NAC_INTERNET_FEATURES` (default 1,2,3,4,6). The screen shows Apple CarPlay, Connected Apps, MirrorLink, Android Auto with Connectivity / Vehicle Apps tabs: `logs/screenshots/keys5-02-apps.png`.
- Navigation: NavigationApp runs from boot on the unit (`unfocussed.target`, `StartMode=autostart`), so the master never boosts it. `live.sh` now starts `navapp.service` 60 s after the session starts. The app starts and builds NAVIGATION_0001, but does not show a screen yet; the master keeps "The module is loading" up.
- `guest-src/radiod.c` (`nac-radiod`): tuner stand-in for brsCore (DIRANA3 over I2C) on `com.continental_corporation.DBus.radioservices.RadioMessageService` plus AudioManager and HwModule names; to be validated.
