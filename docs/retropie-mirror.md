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

- Panel identity: the two SunFounder 3.5" variants (MHS-3.5inch Display-IPS
  with the converter, and the 3.5inch RPi Display without it) cannot be told
  apart from software: EDID is generated by our driver, the add-on boards have
  no ID pin, and the display bus is write-only. Panel selection must be a
  user choice (installer question / flag), not auto-detection.
- For the same reason the presence of the TFT cannot be auto-detected:
  the overlay binds regardless. HDMI mode selection must be explicit (R7).

## 6. Current status (2026-12-22)

- Driver builds and runs on 5.10.103-v7l+ armv7l; card2-SPI-1 connected,
  480x320. Colour-bar test via libdrm SetCrtc confirmed on the physical panel
  (colours and orientation correct).
- Mirror prototype works: HDMI (480x320) picture appears on the TFT, verified
  by the user.
- Branch `feat/kernel-5.10-retropie` (PR #72): legacy build support, the
  `spi_bus_lock` fix and no-fbdev legacy probe.
- Still scratch on the test machine, not packaged yet:
  - `/tmp/mirror` binary + source in the workbench scratch area;
  - `/boot/config.txt`: appended `hdmi_cvt` block and
    `dtoverlay=sunfounder-tft35ips,speed=40000000`;
  - module installed by hand in `/lib/modules/5.10.103-v7l+/updates/`;
  - the mirror is started by hand (lost on reboot).

## 7. Next steps

1. Restore the SPI clock to the normal 125 MHz and re-measure; profile the
   mirror loop (snapshot / convert / DirtyFB / SPI), then optimise (double
   buffering, only deliver changed frames, cheaper colour conversion).
2. Move the mirror into the repo as a supported tool/service:
   - explicit manual mode switch (e.g. `sf-tft mirror on|off` / install-time
     option) that applies and reverts the HDMI custom-mode block and starts or
     stops the service;
   - default stays HDMI-only at the display's native mode; mirror mode is the
     opt-in dual-display mode at 480x320;
   - `sf-tft uninstall` removes everything and restores the backups.
3. Extend kernel support: build/DKMS path for 5.10 armv7l in the installer/CI
   if RetroPie is to be a supported target.
4. Extended display (R2 preferred variant): requires a compositor able to
   drive two DRM devices (or equivalent) on this 32-bit buster image; not
   attempted yet, the mirror fallback is the committed deliverable.
5. Documentation: RetroPie section in the repo README and in the product
   specification sheet.

## 8. Acceptance checklist for the mirror fallback

- [ ] Fresh RetroPie Pi 4: install creates the overlay line only; HDMI runs
      at its native mode until the user turns mirror mode on.
- [ ] Mirror mode on: RetroPie renders at 480x320; HDMI and TFT both show the
      same picture; TFT content is 1:1 480x320.
- [ ] Mirror mode off / uninstall: `/boot/config.txt` is back to its original
      content; HDMI shows the native mode; no leftover service or module.
- [ ] HDMI remains a working debug path in all states.
- [ ] No regression on the already supported kernels/distros.
