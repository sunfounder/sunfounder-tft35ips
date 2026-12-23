# AGENTS.md — sunfounder-tft35ips

Guidance for anyone (human or AI) changing this repository.

## What this repository is

DRM/KMS driver, device-tree overlay, installer and support tools for the
SunFounder 3.5" IPS TFT display (480x320, ST7796S controller + ADS7846 resistive
touch) on Raspberry Pi 4 / 5 and compatible boards.

## Layout

| Path | What it is |
| --- | --- |
| `driver/sunfounder-tft35ips.c` | main DRM driver (kernel >= 6.1 path and the `SF_TFT_LEGACY` path for older kernels) |
| `driver/sunfounder-tft35ips-7x.c` | kernel >= 7.x variant |
| `driver/sunfounder-tft35ips-overlay.dts` | device-tree overlay; `rotate=` is passed as an integer property (`"rotation:0"`) |
| `install.sh` | installer: prebuilt module or DKMS, overlay, tools, boot/desktop integration |
| `tools/` | `sf-tft` CLI, `touch-calibrate`, `sf-tft-mirror.c` (RetroPie mirror daemon), its `.service` unit, helper scripts and desktop files |
| `.github/workflows/` | kernel-module CI (prebuilt per kernel + DKMS deb) |
| `docs/retropie-mirror.md` | requirements + design notes for RetroPie dual display (HDMI + 3.5") |

## Build and test

- On the target: `make -C driver KERNELDIR=/usr/src/linux-headers-$(uname -r) ARCH=arm64 modules`
  (use `ARCH=arm` on armv7l).
- The kernel module is built against the running kernel's headers; the CI
  prebuilds it for the supported kernels and DKMS is the fallback.
- Before proposing a change, at least: compile on the target kernel, load the
  module, confirm `card*-SPI-1` reports `connected` with mode 480x320 and that
  the panel shows the expected picture.

## Conventions

- Branch from `main`, open a PR; the owner reviews and merges. Do not merge
  your own PR without being asked.
- Commits, PR titles/bodies and issues are in English and describe the
  behaviour change (what was wrong, what is different).
- Keep changes scoped to the requested item. No drive-by reformatting or
  "while I was there" edits to unrelated files.
- Test on a real machine when the change touches hardware timing; record the
  kernel version, architecture and board in the PR.

## Kernel compatibility notes

- Kernels before 6.1 use the `SF_TFT_LEGACY` path:
  - headers: `drm/drm_fb_helper.h`, `drm/drm_gem_cma_helper.h`,
    `drm/drm_gem_framebuffer_helper.h` (not `drm_fbdev_generic.h` /
    `drm_gem_dma_helper.h`);
  - GEM ops are `DEFINE_DRM_GEM_CMA_FOPS` / `DRM_GEM_CMA_DRIVER_OPS_VMAP`;
  - there is no `DRM_MIPI_DBI_SIMPLE_DISPLAY_PIPE_FUNCS`; the simple-pipe
    callbacks are spelled out in `waveshare_pipe_funcs`;
  - `spi_driver.remove` returns `int` and `struct drm_driver` cannot be `const`.
- **Do not call `spi_bus_lock()` around `mipi_dbi_spi_transfer()` in the
  legacy path.** Kernel 5.10's `spi_sync()` takes `controller->bus_lock_mutex`
  itself, so locking it first deadlocks the calling task against itself. The
  modern path keeps the lock (it protects the D/C command+data pair).
  Verified on 5.10.103-v7l+ (Raspbian 10 buster, armv7l, Pi 4).
- On the legacy path the probe does not register fbdev emulation: there is no
  `/dev/fb1`. Frames reach the panel through the DRM damage path
  (`drmModeSetCrtc`, then `drmModeDirtyFB`).
- RetroPie on Pi 3 has **no vc4 KMS**: its `config.txt` enables
  `vc4-fkms-v3d` only in the `[pi4]` section, so `/sys/class/drm` has no HDMI
  connector at all (only the panel's own card) and EmulationStation uses the
  legacy dispmanx stack. `sf-tft-mirror` must then rely on the dispmanx
  display info, not on a DRM connector. Verified on Pi 3 Model B,
  5.10.103-v7+ armv7l.
- Do not "fix" compatibility by upgrading the user's OS or by editing boot
  configuration without the owner's explicit OK.

## System configuration belongs to the user

- Do not change the user's system configuration by default: display mode,
  desktop, panel/taskbar, input, network, kernel cmdline — leave them alone.
- Prefer a driver or tool-level solution. If a system-level change is
  indispensable (overlay line, boot config, service), it must be:
  opt-in, minimal, documented, backed up, reversible, and undone by
  `sf-tft uninstall`.
- Experimental changes must be rolled back before handing the machine back.
- See `docs/retropie-mirror.md` § Requirements (R3) for the current case.

## Display requirements (current)

- HDMI and the 3.5" panel must both show the same session at the same time.
  Preferred: extended display. Acceptable fallback ("保底方案"): mirrored
  display.
- The smallest screen is the baseline: the session is rendered at **480x320**
  (1:1 on the TFT); HDMI may show that same 480x320 picture (low resolution).
- **The TFT must not depend on HDMI being present (R8):** with no HDMI cable /
  monitor (or a monitor not detected at boot) the 3.5" panel must still light
  up with visible content and stay usable on its own. `hdmi_force_hotplug=1`
  is only a mitigation for late-waking monitors, not a substitute for this.
- Keep HDMI usable as the debug path; a broken small-screen setup must not
  lock the operator out.
- Dual display is manual and opt-in: `sudo sf-tft mirror on` writes the marked
  480x320 HDMI block and enables `sunfounder-tft35ips-mirror.service` (reboot
  to apply); `sudo sf-tft mirror off` removes the block and disables the
  service. The installer installs the mirror binary/unit but does not enable
  them. The panel's presence cannot be auto-detected.
