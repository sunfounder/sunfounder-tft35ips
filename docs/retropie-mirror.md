# RetroPie dual display (HDMI + 3.5" TFT) — requirements and design notes

Status: working prototype, 2026-12-22. Target machine: Raspberry Pi 4 Model B
Rev 1.5, RetroPie on Raspbian GNU/Linux 10 (buster), kernel
5.10.103-v7l+ (armv7l, 32-bit), `dtoverlay=vc4-fkms-v3d`, ST7796S panel on
SPI0 CS0 + ADS7846 touch on CS1.

## 1. Goal

Make the SunFounder 3.5" IPS TFT usable as a RetroPie display together with
HDMI on the same Raspberry Pi.

## 2. Requirements

| ID | Requirement | Priority |
| --- | --- | --- |
| R1 | The HDMI monitor and the 3.5" TFT must show a picture **at the same time**. | must |
| R2 | Preferred: independent outputs (extended display). Acceptable fallback: both show the same picture (mirrored). **Mirroring is the guaranteed baseline solution.** | must |
| R3 | The smallest screen is the baseline: the session is rendered at **480x320**. Do not push 1080p at the TFT; the TFT shows 480x320 1:1. HDMI may show the same 480x320 picture (accepted to look low-resolution). | must |
| R4 | Do not casually change the user's system configuration. Prefer a driver or tool-level solution. Any system-level change that is unavoidable must be minimal, opt-in, documented, backed up, reversible, and undone on uninstall. Experimental changes are rolled back. | must |
| R5 | HDMI stays usable for debugging. If the TFT or its setup breaks, the operator must still be able to recover (HDMI picture and/or SSH). | must |
| R6 | Do not regress the existing supported systems: Raspberry Pi OS Bullseye/Bookworm/Trixie, Debian 64-bit, Kali X11, Ubuntu raspi 7.3 kernels. HDMI-only use must remain possible. | must |
| R7 | Switching between "HDMI only" and "dual display (mirror)" is an explicit user action; the TFT's presence cannot be auto-detected (see §5). | should |
| R8 | **The TFT must not depend on HDMI being present.** With no HDMI cable / monitor (or a monitor that is not detected at boot), the 3.5" panel must still light up with visible content — not stay dark — and must remain usable as a display on its own. | must |
| R9 | HDMI hotplug must not break the panel: unplugging/reconnecting HDMI while running must not leave the panel dark or the mirror stuck in a restart loop. | should |

### Notes on R8 — no HDMI

- `hdmi_force_hotplug=1` (in the mirror block) only makes the Pi *pretend*
  HDMI is there so the 480x320 mode and ES come up; it is a mitigation for
  late-waking monitors, **not** a solution for R8.
- Acceptable minimum: with no HDMI display the panel shows a readable
  fallback screen (e.g. "HDMI not detected" + recovery hint), instead of
  staying dark or the service crash-looping.
- Target: the panel works standalone — RetroPie renders on the panel's own
  DRM card at 480x320 (ES/RetroArch on card2) with no HDMI at all.
- The fallback must not depend on system-config edits beyond the mirror-mode
  block (R4), and must recover automatically when HDMI comes back (R9).

### Notes on R4 — what "do not change system configuration" means here

- The user's desktop/OS settings (display resolution/mode, taskbar, input,
  network, cmdline, themes) are the user's, not ours.
- The only acceptable system-level changes are the tiny pieces needed to make
  the TFT work, and they have to be explicit and reversible:
  - one overlay line in `/boot/config.txt` (already done by the installer);
  - for the mirror experiment only: a small HDMI custom-mode block in
    `/boot/config.txt`.
- Experiments such as forcing HDMI to 480x320 must not be left behind silently.
  They belong to an opt-in "mirror mode"; turning that mode off restores the
  original HDMI configuration.
- Our own one-off tests (`speed=40000000` overlay parameter, manually installed
  module, `/tmp/mirror` prototype) are scratch state and must be cleaned up or
  turned into supported, reversible tooling.

## 3. Current picture of the system (facts measured on the machine)

- EmulationStation (RetroPie fork v2.10.1rp, SDL2 2.0.10) renders with GL on
  **card1 (vc4)** through KMSDRM/EGL (Mesa 19.3.2, V3D 4.2). `fb0` is not
  updated while ES runs (it read back black), so copying `fb0` is not a way to
  mirror RetroPie.
- With `dtoverlay=vc4-fkms-v3d`, `dispmanx` snapshot from the firmware works:
  `vc_dispmanx_snapshot(vc_dispmanx_display_open(0), resource, 0)` returns the
  composed HDMI picture (verified: the ES "WELCOME / NO GAMEPADS DETECTED"
  dialog was captured). `vc_dispmanx_display_get_info` reports the mode
  (3840x2160 before the mode change, 480x320 after).
- Our driver creates an independent DRM card **card2** with connector
  `card2-SPI-1` (480x320). A user-space DRM client on card2 can own the mode:
  dumb buffer RGB565, `drmModeSetCrtc` shows it; subsequent frames are pushed
  with `drmModeDirtyFB` (full 480x320 clip) and reach the panel through
  `mipi_dbi_pipe_update -> mipi_dbi_fb_dirty -> waveshare_command -> SPI`.
- HDMI custom mode used for the 480x320 baseline: appended to
  `/boot/config.txt` (backup `/boot/config.txt.bak-tft35ips-2`):
  ```
  hdmi_group=2
  hdmi_mode=87
  hdmi_cvt=480 320 60 1 0 0 0
  ```
  After reboot the HDMI connector exposes a single mode 480x320
  (`/proc/cmdline` video=HDMI-A-1:480x320M@59 is filled in by the firmware),
  `fb0` is 480x320, ES starts at 480x320. The monitor accepted the signal.
- The ES screen at this state contains a noisy grey block on the left
  (appears as a pale square on the TFT). Verified not to come from the driver
  or the mirror: after `rmmod sunfounder_tft35ips` the block was still in the
  HDMI snapshot. It is part of what EmulationStation itself draws on this
  image.

## 4. Architecture (mirror fallback, current prototype)

```
EmulationStation  (SDL2 KMSDRM, GL/Mesa V3D, card1 = vc4 HDMI, 480x320)
        |
        |  vc_dispmanx_snapshot(display 0) + vc_dispmanx_resource_read_data
        v
   RGBA32 480x320 frame  (user-space mirror daemon)
        |
        |  area-average / 1:1 convert to RGB565, write in DRM dumb buffer
        v
   card2 (sunfounder-tft35ips)  drmModeSetCrtc once, drmModeDirtyFB per frame
        |
        v
   mipi_dbi_pipe_update -> mipi_dbi_fb_dirty -> waveshare_command -> SPI -> ST7796S
```

- The daemon is the DRM master of card2 only; HDMI/ES are untouched.
- With the 480x320 HDMI mode no scaling is needed: 1:1 copy (the code also
  handles a larger display mode by factor = width/480, area-average down to
  480 wide and letterbox to 480x320; that path ran at 1.84 fps at 3840x2160).
- Measured on the 480x320 mode: **3.68 fps** with the SPI limited to 40 MHz
  (test setting). Still slow; see §6.

## 5. Gotchas proven during bring-up (do not repeat)

| Symptom | Cause | Fix |
| --- | --- | --- |
| `rotate=` had no effect | overlay property was a string; driver read an integer | `rotate = <&...>,"rotation:0";` (already in main since v1.0.17) |
| module does not build on 5.10 | headers/APIs are the pre-6.1 ones (`drm_gem_cma_helper`, `drm_fb_helper`, no simple-pipe macro, int-returning remove, non-const `drm_driver`) | `SF_TFT_LEGACY` branch in `driver/sunfounder-tft35ips.c` |
| `fbset`/`SetCrtc`/any DRM commit hangs in D state, never finishes | `waveshare_command` called `spi_bus_lock()` around `mipi_dbi_spi_transfer()`; kernel 5.10's `spi_sync()` takes the same `bus_lock_mutex` itself → self-deadlock (mutex owner read back with a debug module was the calling task itself) | do not take `spi_bus_lock` on the `SF_TFT_LEGACY` path |
| `kworker/u8:*` sits in D | it is vc4's own `commit_work` waiting for a GPU fence (dma_fence wait), unrelated to the SPI hang | ignore |
| writing `/dev/fb1` shows nothing on 5.10 | generic fbdev is not registered on the legacy path; and fbdev emulation needed an explicit `fb_set_par` to modeset the panel anyway | drive card2 through DRM directly (SetCrtc + DirtyFB) |
| systemctl reboot left the machine on the network but without SSH | with a hung D-state task in the user's syscall, logind shutdown stops services and then stalls | power-cycle; after the SPI fix, normal reboots work |
| white square on the mirrored TFT | in the HDMI picture itself (ES), present with our driver unloaded | not a mirror bug |
| two 4K dispmanx resources fail (`resource_create failed`) | GPU memory when mirror and a snapshot tool both allocate 3840x2160 RGBA | smaller (480x320) resources now; only one owner |
| launching a game: RetroArch segfaults (`MESA-LOADER: failed to open sunfounder-tft35ips ... failed to load driver`, then `Segmentation fault`) | RetroArch 1.10's KMS context (`gfx/drivers_context/drm_ctx.c`) enumerates `/dev/dri` and picks the first openable card with a connected connector — ours — hands the fd to Mesa, which tries to load a DRI driver named after our DRM driver and crashes. The vc4 card (480x320@59) is only tried after ours fails to open. | The panel DRM node must be root-only. The plain `fchmod(fd, 0600)` done by `sf-tft-mirror` was undone by udev/logind (0660 + uaccess) after the next cold boot - the game crashed again. Fixed with a udev rule `72-sunfounder-tft-drm.rules` (installed by `sf-tft mirror on`, and by `install.sh` when `/opt/retropie` exists): matches the card under the `sunfounder-tft35ips` SPI driver and sets `TAG-="uaccess", MODE="0600", GROUP="root"`. Verified after `udevadm trigger`: user `pi` gets EACCES opening `/dev/dri/card2`, the root mirror keeps running, RetroArch verbose logs "Couldn't open DRM device" for the panel then selects the vc4 connector at 58.6 Hz and a game starts. |
| launching a game: kernel Oops `Unable to handle kernel NULL pointer dereference` at `strlen <- drm_copy_field <- drm_version` (Comm: retroarch) | `drm_driver.date` was not set (NULL); `DRM_IOCTL_VERSION` (`drmGetVersion()`, which RetroArch calls when it enumerates DRM cards at startup) does `strlen()` on date/name/desc | set `.date` in both `driver/sunfounder-tft35ips.c` and `-7x.c`; verified `drmGetVersion(card2)` returns `name=sunfounder-tft35ips date=20261223 desc=Sunfounder TFT35IPS` with no Oops |
| after a cold power-on the TFT stays dark; dmesg says `No displays found. Consider forcing hotplug if HDMI is attached`, no `card*-HDMI-A-1` connector appears | the monitor was not detected when the Pi booted; without the HDMI output EmulationStation has no screen and the dispmanx snapshot returns garbage | `hdmi_force_hotplug=1` in the mirror block: the HDMI connector and the 480x320 mode are generated at boot even when the monitor wakes late. Verified: cold-boot state + reboot -> `card1-HDMI-A-1 connected 480x320`, mirror active, ES running |

- Panel identity: the two SunFounder 3.5" variants (MHS-3.5inch Display-IPS
  with the converter, and the 3.5inch RPi Display without it) cannot be told
  apart from software: EDID is generated by our driver, the add-on boards have
  no ID pin, and the display bus is write-only. Panel selection must be a
  user choice (installer question / flag), not auto-detection.
- For the same reason the presence of the TFT cannot be auto-detected:
  the overlay binds regardless. HDMI mode selection must be explicit (R7).

## 6. Current status (2026-12-22, after packaging)

- Driver builds and runs on 5.10.103-v7l+ armv7l; card2-SPI-1 connected,
  480x320. Colour bars via direct libdrm `SetCrtc` were confirmed on the panel
  (colours and orientation correct).
- Mirror is now in the repository:
  - `tools/sf-tft-mirror.c` -> `/usr/local/bin/sf-tft-mirror` (finds the
    `card*-SPI-1` DRM card itself, so the card number may change);
  - `tools/sunfounder-tft35ips-mirror.service` ->
    `/etc/systemd/system/sunfounder-tft35ips-mirror.service`, **disabled by
    default**;
  - `sf-tft mirror on|off|status` adds/removes the marked `hdmi_cvt` block in
    `config.txt` (first backup: `config.txt.bak-tft35ips-mirror`) and
    enables/disables the service. `sf-tft uninstall` removes the block,
    disables the service and deletes the binary and unit as well.
- Verified on the Pi 4 RetroPie:
  - `sudo sf-tft mirror on` + reboot -> HDMI reports 480x320, the mirror
    service is active, `sf-tft-mirror` auto-starts and drives the panel; the
    user confirmed the mirrored picture and colours;
  - `sudo sf-tft mirror off` + reboot -> block removed, service disabled and
    not running, HDMI back to its native 3840x2160 (34 modes);
  - turned back on afterwards (current state: mirror on).
- R8/R9 implemented in `sf-tft-mirror.c`: when no valid HDMI display is
  found (no connected HDMI connector or an unusable dispmanx mode), the daemon
  no longer exits; it paints a built-in 480x320 **"HDMI NOT DETECTED"** screen
  (RLE bitmap in `tools/sf-tft-fallback.h`, generated by
  `tools/gen-fallback-header.py`) on the panel's DRM card, re-checks every
  500 ms and resumes mirroring automatically when HDMI is back. A lost
  snapshot during a frame drops back to the fallback path too. The mirror
  block also sets `hdmi_force_hotplug=1`, so a missing/late monitor still
  leaves a virtual HDMI output for ES to render on; the panel then mirrors
  that through the normal path. Test hook: `SF_TFT_MIRROR_FORCE_FALLBACK=1`
  forces the fallback screen. Smoke test of the forced fallback passed
  (log: "HDMI not detected - showing the fallback screen on the panel").
  **R8 verified on the physical machine (2026-12-23):** user cold-booted with
  the HDMI cable unplugged; the 3.5" panel showed the normal RetroPie picture
  (virtual HDMI output from `hdmi_force_hotplug=1`, mirror active), so no
  fallback screen was needed in that path.
- Performance at 125 MHz SPI (480x320): static loop ~46.5 fps (snapshot+read
  4.9 ms, convert+diff 12.2 ms, damage none -> no SPI, sleep 4.1 ms).
  Full-screen change: `drmModeDirtyFB` ~58 ms -> about 14 fps ceiling; the
  damage-only update scales with the changed area.
- Colour bug found during bring-up: the first prototype read the dispmanx
  `VC_IMAGE_RGBA32` snapshot as B,G,R,A (taking B from byte 2). Red joystick
  became blue (R/B swapped). Byte order is R,G,B,A; fixed in
  `tools/sf-tft-mirror.c`. This was a prototype bug, not a driver or SPI speed
  issue (colour bars had always been right).
- Driver branch `feat/kernel-5.10-retropie` (PR #72) was merged into main
  (merge `aa11b79`); v1.0.19 was released from main (29 assets).
- Fixes after v1.0.19, now on main: libdrm header path check in the installer
  (`8770d87`), `.date` set only before kernel 6.18 (`cd73a33`, CI had failed
  on 6.18/7.3 where the field is gone), installer DKMS module path checks
  (`5afbcd4`, `cb7921d`), Pi 3 no-KMS HDMI check (`338b9e5`).
- RetroPie game launch (Pi 4): after the `drm_driver.date` NULL deref fix and
  the udev rule that keeps the panel DRM card root-only, RetroArch skips the
  panel card, uses vc4 KMS and NES games run; user-tested smooth.
- Clean-card install verification (2026-12-23):
  - **Pi 4 Model B Rev 1.5** (RetroPie buster, 5.10.103-v7l+, armv7l, fresh
    card): `install.sh` with `TFT35IPS_BUILD_FROM_SOURCE=1` succeeded
    (DKMS deb of v1.0.18 predated the 5.10 fixes; v1.0.19 fixed that).
    After reboot: driver loaded, mirror off by default and HDMI native
    3840x2160 (34 modes); `sf-tft mirror on` + reboot -> HDMI 480x320, mirror
    active, `/dev/dri/card2` 0600 root root.
  - **Pi 3 Model B Rev 1.2** (RetroPie buster, 5.10.103-v7+, armv7l, fresh
    card): default `install.sh` (no flag, v1.0.19 deb + installer fixes on
    main) built through DKMS on the machine and exited 0. DKMS installed the
    module to `/lib/modules/<kver>/updates/sunfounder-tft35ips.ko`, so the
    installer check must accept both `updates/` and `updates/dkms/`.
  - **Pi 3 has no vc4 KMS**: RetroPie's `config.txt` enables `vc4-fkms-v3d`
    only in its `[pi4]` section. `/sys/class/drm` on the Pi 3 contains only
    `card0` / `card0-SPI-1` (our panel), no HDMI connector; EmulationStation
    runs on the legacy dispmanx stack. `sf-tft-mirror` now treats "no
    HDMI-named DRM connector at all" as unknown and lets the dispmanx display
    query decide; log becomes `sf-tft-mirror: /dev/dri/card0 480x320 -> HDMI
    480x320 (scale 1/1), 480x320 panel`. User confirmed the Pi 3 panel lights
    and games run.

### Still open

- `sudo sf-tft uninstall` end-to-end after the udev rule / installer changes.
- Touch: ADS7846 is present as `/dev/input/event0`, but RetroPie/ES does not
  map it to the UI and `touch-calibrate` needs X11/Wayland. Not addressed yet.
- Extended display (R2 preferred variant): needs a compositor able to drive
  two DRM devices on this 32-bit buster image; not attempted.
- Product specification sheet / docs mention of RetroPie.

## 7. Next steps

1. Touch calibration / mapping for RetroPie.
2. `sudo sf-tft uninstall` end-to-end after the udev rule changes.
3. Performance: cheaper conversion, double buffering, idle throttling; measure
   on Pi 3 as well.
4. Extended display research.
5. Product specification sheet update (RetroPie / Pi 3 / mirror).

## 8. Acceptance checklist for the mirror fallback

- [x] Mirror mode on (manual): HDMI + TFT show the same 480x320 picture; TFT
      1:1; colours correct; service auto-starts after reboot.
- [x] Mirror mode off: config block removed, service disabled, HDMI native
      3840x2160 again after reboot; HDMI remains the debug path.
- [x] R8: cold boot with the HDMI cable **unplugged** -> the 3.5" panel shows
      the normal RetroPie picture (2026-12-23, user-tested). With
      `hdmi_force_hotplug=1` the virtual HDMI output still exists, ES renders
      at 480x320 and the mirror drives the panel; the built-in "HDMI NOT
      DETECTED" fallback screen is a second line of defence (smoke-tested with
      `SF_TFT_MIRROR_FORCE_FALLBACK=1`, not reached by a plain unplug).
- [x] R9: unplug / replug HDMI while running -> user-tested 2026-12-23, no
      problem (panel recovers; no dark screen or restart loop).
- [x] RetroPie game launch: user-tested 2026-12-23 (game runs, mirror shows
      it, smooth). After a cold boot the udev rule keeps the panel card
      root-only, so RetroArch uses vc4 and no longer segfaults; verified by
      the user again after the rule was installed.
- [x] Fresh install through `install.sh` on RetroPie: Pi 4 (source-build flag,
      v1.0.18) and Pi 3 Model B (default path, main with installer fixes).
- [x] Pi 3 Model B: mirror active at 480x320 on the legacy dispmanx stack (no
      vc4 KMS / no DRM HDMI connector); user confirmed panel lit and games run.
- [ ] `sudo sf-tft uninstall` end-to-end on RetroPie (code added, not run).
- [ ] No regression on the already supported kernels/distros (v1.0.19 CI built
      all supported kernels; not installed/run on those machines).
