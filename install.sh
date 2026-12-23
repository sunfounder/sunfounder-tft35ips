#!/bin/bash
#
# SunFounder TFT 3.5" IPS display (ST7796S) installer
#
#   curl -sSL https://raw.githubusercontent.com/sunfounder/sunfounder-tft35ips/main/install.sh | sudo bash
#
# Installs:
#   - the DRM kernel module: downloaded prebuilt from the GitHub release, built
#     by CI for the running kernel (no kernel headers needed)
#   - the device-tree overlay
#   - sf-tft (doctor / calibrate / status) and the touch calibration tool
#   - dtoverlay=sunfounder-tft35ips in config.txt
#
# Environment overrides:
#   TFT35IPS_BUILD_FROM_SOURCE=1   compile locally instead of downloading (needs
#                                  kernel headers; DKMS is used when available)
#   TFT35IPS_COMMIT=<sha>          install tools/overlay from a specific commit
#   TFT35IPS_REPO=... TFT35IPS_BRANCH=... TFT35IPS_DIR=...
#   TFT35IPS_RELEASES=<url>        release download base URL
#   TFT35IPS_NO_REBOOT_PROMPT=1    do not ask to reboot at the end
#   TFT35IPS_PANEL=ips|non-ips     panel model; when neither this nor --panel
#                                  is given the installer asks on the terminal
#
# Panel selection (the two panels cannot be told apart in software):
#   --panel ips       MHS-3.5inch Display-IPS   (ST7796S, default)
#   --panel non-ips   3.5inch RPi Display      (ILI9486, non-IPS)
#   e.g. curl -sSL .../install.sh | sudo bash -s -- --panel non-ips

set -e

DRIVER_REPO="${TFT35IPS_REPO:-https://github.com/sunfounder/sunfounder-tft35ips.git}"
DRIVER_BRANCH="${TFT35IPS_BRANCH:-main}"
RELEASE_URL="${TFT35IPS_RELEASES:-https://github.com/sunfounder/sunfounder-tft35ips/releases/latest/download}"
DKMS_VERSION="1.0.0"
DKMS_SRC="/usr/src/sunfounder-tft35ips-$DKMS_VERSION"

KVER="$(uname -r)"
case "$(uname -m)" in
    aarch64) ARCH=arm64 ;;
    armv7l|armv6l) ARCH=arm ;;
    *) ARCH="$(uname -m)" ;;
esac

USER_NAME="${SUDO_USER:-$USER}"
USER_HOME=$(getent passwd "$USER_NAME" | cut -d: -f6)
[ -z "$USER_HOME" ] && USER_HOME="$HOME"
INSTALL_DIR="${TFT35IPS_DIR:-$USER_HOME/sunfounder-tft35ips}"

log() { printf '\033[34m%s\033[0m\n' "$1"; }
ok()  { printf '\033[32m[✓]\033[0m %s\n' "$1"; }
warn() { printf '\033[33m[!]\033[0m %s\n' "$1"; }
die() { printf '\033[31m[✗]\033[0m %s\n' "$1" >&2; exit 1; }

download() {
    # download <url> <dest>; curl, wget or python3, whichever is available
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --retry 2 -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$2" "$1"
    elif command -v python3 >/dev/null 2>&1; then
        python3 -c 'import sys,urllib.request; urllib.request.urlretrieve(sys.argv[1], sys.argv[2])' "$1" "$2"
    else
        return 1
    fi
}


if [ "$EUID" -ne 0 ]; then
    die "Please run as root: curl -sSL ... | sudo bash"
fi

# ---- panel selection (IPS / non-IPS); cannot be detected in software ----
PANEL="${TFT35IPS_PANEL:-}"
while [ $# -gt 0 ]; do
    case "$1" in
        --panel) PANEL="${2:-}"; [ $# -ge 2 ] && shift || true ;;
        --panel=*) PANEL="${1#--panel=}" ;;
        --ips) PANEL=ips ;;
        --non-ips|--nonips) PANEL=non-ips ;;
        *) die "unknown option: $1 (supported: --panel ips|non-ips)" ;;
    esac
    shift
done
normalize_panel() {
    case "$(printf '%s' "$1" | tr 'A-Z' 'a-z')" in
        ips|mhs35ips|mhs-3.5inch-display-ips|st7796|st7796s) printf 'ips' ;;
        non-ips|nonips|non_ips|rpi|rpi-display|3.5inch-rpi-display|ili9486) printf 'non-ips' ;;
        *) return 1 ;;
    esac
}
if [ -z "$PANEL" ]; then
    if [ -r /dev/tty ] && [ -w /dev/tty ] && [ -z "${TFT35IPS_NO_PROMPT:-}" ]; then
        printf '\nWhich 3.5" display do you have?\n  1) MHS-3.5inch Display-IPS  (IPS, ST7796S)   [default]\n  2) 3.5inch RPi Display      (non-IPS, ILI9486)\nSelect [1/2]: ' > /dev/tty
        read -r _ans < /dev/tty || _ans=1
        case "$_ans" in
            2|non-ips|nonips|non_ips|rpi) PANEL=non-ips ;;
            *) PANEL=ips ;;
        esac
    else
        PANEL=ips
    fi
fi
_PANEL_NORM="$(normalize_panel "$PANEL")" || die "unknown panel '$PANEL' (use ips or non-ips)"
PANEL="$_PANEL_NORM"
if [ "$PANEL" = "non-ips" ]; then
    PANEL_NAME="3.5inch RPi Display (non-IPS, ILI9486)"
    OVERLAY_LINE="dtoverlay=sunfounder-tft35ips,panel_type=1"
else
    PANEL_NAME="MHS-3.5inch Display-IPS (ST7796S)"
    OVERLAY_LINE="dtoverlay=sunfounder-tft35ips"
fi
echo "Panel: $PANEL_NAME"

CONFIG_TXT=""
for p in /boot/firmware/config.txt /boot/config.txt; do
    if [ -f "$p" ]; then CONFIG_TXT="$p"; break; fi
done
[ -z "$CONFIG_TXT" ] && die "config.txt not found"

# Ubuntu keeps the firmware files under /boot/firmware/<os_prefix>/, so honour
# the os_prefix set in config.txt before falling back to the usual paths
OS_PREFIX=""
if [ -n "$CONFIG_TXT" ]; then
    OS_PREFIX=$(sed -n 's/^[[:space:]]*os_prefix=\([^[:space:]]*\).*/\1/p' "$CONFIG_TXT" | tail -1)
fi
BASE_DIR=/boot/firmware
[ -d "$BASE_DIR" ] || BASE_DIR=/boot
OVERLAY_DIR=""
for p in "$BASE_DIR/${OS_PREFIX}overlays" "$BASE_DIR/overlays" /boot/overlays; do
    if [ -d "$p" ]; then OVERLAY_DIR="$p"; break; fi
done
if [ -z "$OVERLAY_DIR" ]; then
    mkdir -p "$BASE_DIR/${OS_PREFIX}overlays" 2>/dev/null && OVERLAY_DIR="$BASE_DIR/${OS_PREFIX}overlays"
fi
[ -z "$OVERLAY_DIR" ] && die "overlay directory not found"

log "1/4 Install dependencies"
apt-get update -qq || warn "apt-get update failed, continuing"
apt-get install -y git device-tree-compiler python3-evdev python3-gi python3-gi-cairo \
    >/dev/null || warn "some packages were not installed"
command -v git >/dev/null 2>&1 || die "git is required but could not be installed (apt-get install -y git)"
command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || \
    command -v python3 >/dev/null 2>&1 || die "curl, wget or python3 is required to download files"
ok "dependencies"

log "2/4 Download files"
rm -rf "$INSTALL_DIR"
git clone --depth=1 --branch "$DRIVER_BRANCH" "$DRIVER_REPO" "$INSTALL_DIR"
chown -R "$USER_NAME:$USER_NAME" "$INSTALL_DIR"
SRC="$INSTALL_DIR"
ok "repository cloned to $INSTALL_DIR"

log "3/4 Install driver module"
if [ "${TFT35IPS_BUILD_FROM_SOURCE:-}" = "1" ]; then
    apt-get install -y build-essential dkms >/dev/null || warn "some packages were not installed"
    if [ ! -d "/usr/src/linux-headers-$KVER" ]; then
        apt-get install -y "linux-headers-$KVER" >/dev/null 2>&1 \
            || apt-get install -y raspberrypi-kernel-headers >/dev/null 2>&1 \
            || true
    fi
    [ -d "/usr/src/linux-headers-$KVER" ] || die "kernel headers for $KVER are missing"

    make -C "$SRC/driver" clean >/dev/null 2>&1 || true
    make -C "$SRC/driver" || die "driver build failed"
    rm -rf "$DKMS_SRC"
    install -d "$DKMS_SRC"
    cp -a "$SRC/driver/." "$DKMS_SRC/"
    cp "$SRC/dkms.conf" "$DKMS_SRC/dkms.conf"
    if command -v dkms >/dev/null 2>&1; then
        dkms remove -m sunfounder-tft35ips -v "$DKMS_VERSION" --all >/dev/null 2>&1 || true
        dkms add -m sunfounder-tft35ips -v "$DKMS_VERSION" >/dev/null
        dkms build -m sunfounder-tft35ips -v "$DKMS_VERSION" >/dev/null
        dkms install --force -m sunfounder-tft35ips -v "$DKMS_VERSION" >/dev/null
        ok "driver built and installed with DKMS"
    else
        make -C "$SRC/driver" modules_install
        depmod -a
        ok "driver built and installed"
    fi
else
    MOD_ASSET="sunfounder-tft35ips-${KVER}-${ARCH}.ko.xz"
    DEB_ASSET="sunfounder-tft35ips-dkms_${DKMS_VERSION}_all.deb"
    if download "$RELEASE_URL/$MOD_ASSET" "/tmp/$MOD_ASSET"; then
        xz -df "/tmp/$MOD_ASSET"
        mkdir -p "/lib/modules/$KVER/updates"
        install -m 644 "/tmp/${MOD_ASSET%.xz}" "/lib/modules/$KVER/updates/sunfounder-tft35ips.ko"
        depmod -a
        ok "prebuilt module installed for $KVER ($ARCH)"
    elif download "$RELEASE_URL/$DEB_ASSET" "/tmp/$DEB_ASSET"; then
        # no binary for this exact kernel: use the DKMS package, which builds
        # the module on this machine and therefore needs the kernel headers
        if [ ! -d "/usr/src/linux-headers-$KVER" ]; then
            info "installing kernel headers for $KVER (needed by DKMS)"
            apt-get install -y "linux-headers-$KVER" >/dev/null 2>&1 \
                || apt-get install -y raspberrypi-kernel-headers >/dev/null 2>&1 \
                || true
        fi
        apt-get install -y "/tmp/$DEB_ASSET" || dpkg -i "/tmp/$DEB_ASSET" || apt-get -f install -y
        if ! ls /lib/modules/$KVER/updates/dkms/sunfounder-tft35ips.ko* \
                 /lib/modules/$KVER/updates/sunfounder-tft35ips.ko* 2>/dev/null | grep -q .; then
            die "the DKMS build failed for $KVER.
     Check that the kernel headers are installed and look at the build log:
       sudo apt-get install -y linux-headers-$KVER
       dkms status
       tail -40 /var/lib/dkms/sunfounder-tft35ips/1.0.0/build/make.log"
        fi
        depmod -a >/dev/null 2>&1 || true
        ok "DKMS package installed (module built for $KVER)"
    else
        die "no prebuilt module for kernel $KVER ($ARCH) and the DKMS package
     could not be downloaded.
     - build locally instead (needs kernel headers for $KVER):
         curl -sSL ... | sudo TFT35IPS_BUILD_FROM_SOURCE=1 bash
     - or ask us to cover this kernel (paste the output of 'uname -r'):
         https://github.com/sunfounder/sunfounder-tft35ips/issues"
    fi
fi

if command -v update-initramfs >/dev/null 2>&1; then
    # some distros ship the module inside the initramfs; without this the old
    # copy keeps loading after an upgrade
    update-initramfs -u -k all >/dev/null 2>&1 || warn "update-initramfs failed"
    ok "initramfs updated"
fi

OVL_ASSET="sunfounder-tft35ips-${KVER}-${ARCH}.dtbo"
if ! download "$RELEASE_URL/$OVL_ASSET" "/tmp/$OVL_ASSET"; then
    dtc -@ -I dts -O dtb -o "/tmp/$OVL_ASSET" "$SRC/driver/sunfounder-tft35ips-overlay.dts" \
        || die "overlay build failed"
fi
install -m 644 "/tmp/$OVL_ASSET" "$OVERLAY_DIR/sunfounder-tft35ips.dtbo"
[ -f "$OVERLAY_DIR/sunfounder-tft35ips.dtbo" ] || die "overlay was not installed into $OVERLAY_DIR"
ok "overlay installed in $OVERLAY_DIR"

log "4/4 Install tools and enable the overlay"
install -m 755 "$SRC/tools/sf-tft" /usr/local/bin/sf-tft
# Kali's sudoers secure_path does not include /usr/local/bin, so "sudo sf-tft"
# would not be found there; link it into a directory sudo does search
ln -sf /usr/local/bin/sf-tft /usr/sbin/sf-tft
install -m 755 "$SRC/tools/touch-calibrate/touch-calibrate" /usr/local/bin/touch-calibrate
install -m 755 "$SRC/tools/touch-calibrate/apply-touch-calibration" /usr/local/sbin/apply-touch-calibration
printf '%s ALL=(root) NOPASSWD: /usr/local/sbin/apply-touch-calibration\n' "$USER_NAME" \
    > /etc/sudoers.d/touch-calibrate
chmod 440 /etc/sudoers.d/touch-calibrate
visudo -cf /etc/sudoers.d/touch-calibrate >/dev/null
# the calibration app reads /dev/input/event*, which belongs to the input group
usermod -aG input "$USER_NAME" >/dev/null 2>&1 || true
install -m 644 "$SRC/tools/touch-calibrate/touch-calibrate.desktop" \
    /usr/share/applications/touch-calibrate.desktop
install -m 755 "$SRC/tools/sf-tft-x11-mode" /usr/local/bin/sf-tft-x11-mode
install -m 755 "$SRC/tools/sf-tft-calibrate-once" /usr/local/bin/sf-tft-calibrate-once
# RetroPie dual display (mirror) support. Built on the target; the service is
# installed but NOT enabled: the user opts in with 'sudo sf-tft mirror on'.
if command -v gcc >/dev/null 2>&1 && { [ -f /usr/include/xf86drm.h ] || [ -f /usr/include/libdrm/xf86drm.h ]; } && [ -d /opt/vc/include ]; then
    if gcc -O2 -I/usr/include/libdrm -I/opt/vc/include \
        -I/opt/vc/include/interface/vmcs_host/linux \
        -o /tmp/sf-tft-mirror "$SRC/tools/sf-tft-mirror.c" \
        -ldrm -L/opt/vc/lib -lbcm_host -lvchiq_arm -lvcos -lpthread -lrt; then
        install -m 755 /tmp/sf-tft-mirror /usr/local/bin/sf-tft-mirror
        install -m 644 "$SRC/tools/sunfounder-tft35ips-mirror.service" \
            /etc/systemd/system/sunfounder-tft35ips-mirror.service
        ok "sf-tft-mirror installed (dual display: sudo sf-tft mirror on)"
    else
        warn "sf-tft-mirror could not be built; dual-display feature not installed"
    fi
else
    warn "mirror build deps missing (gcc / libdrm-dev / VC4 userland); dual-display not installed"
fi
# RetroPie: RetroArch's KMS context enumerates /dev/dri and would pick the
# panel's own DRM card (then crash in Mesa). Keep that card root-only for the
# mirror daemon; on other systems leave the device permissions untouched.
if [ -d /opt/retropie ] && [ -f "$SRC/tools/72-sunfounder-tft-drm.rules" ]; then
    install -m 644 "$SRC/tools/72-sunfounder-tft-drm.rules" /etc/udev/rules.d/72-sunfounder-tft-drm.rules
    udevadm control --reload-rules >/dev/null 2>&1 || true
    udevadm trigger --subsystem-match=drm >/dev/null 2>&1 || true
    ok "RetroPie: panel DRM card kept root-only for sf-tft-mirror"
fi
install -d /usr/share/bash-completion/completions
install -m 644 "$SRC/tools/sf-tft.bash" /usr/share/bash-completion/completions/sf-tft
mkdir -p /etc/xdg/autostart
install -m 644 "$SRC/tools/sunfounder-tft35ips-x11.desktop" \
    /etc/xdg/autostart/sunfounder-tft35ips-x11.desktop
install -m 644 "$SRC/tools/sunfounder-tft35ips-calibrate.desktop" \
    /etc/xdg/autostart/sunfounder-tft35ips-calibrate.desktop

# Raspberry Pi OS runs labwc, which needs two per-user settings we cannot infer:
# the touchscreen has no output association, and a new window opens on the
# focused output (with server-side decorations). Both are labwc's documented
# hooks, written idempotently and only when labwc is the desktop.
configure_labwc() {
    RC="/home/$USER_NAME/.config/labwc/rc.xml"
    [ -f "$RC" ] || return 0
    if ! grep -q "ADS7846 Touchscreen" "$RC"; then
        cp "$RC" "$RC.bak-tft35ips"
        sed -i 's#</openbox_config>#\t<touch deviceName="ADS7846 Touchscreen" mapToOutput="SPI-1"/>\n</openbox_config>#' "$RC"
    fi
    if ! grep -q "touch-calibrate" "$RC"; then
        cp "$RC" "$RC.bak-tft35ips"
        if grep -q "<windowRules>" "$RC"; then
            sed -i 's#<windowRules>#<windowRules>\n\t\t<windowRule identifier="touch-calibrate">\n\t\t\t<action name="MoveToOutput" output="SPI-1"/>\n\t\t\t<action name="ToggleFullscreen"/>\n\t\t</windowRule>#' "$RC"
        else
            sed -i 's#</openbox_config>#\t<windowRules>\n\t\t<windowRule identifier="touch-calibrate">\n\t\t\t<action name="MoveToOutput" output="SPI-1"/>\n\t\t\t<action name="ToggleFullscreen"/>\n\t\t</windowRule>\n\t</windowRules>\n</openbox_config>#' "$RC"
        fi
    fi
    chown "$USER_NAME:$USER_NAME" "$RC" 2>/dev/null || true
}
configure_labwc

# the driver only works after a reboot, so the calibration is offered by the
# autostart helper on the first desktop login (it stops once a matrix exists)

# Any desktop that offers an X11 session can be logged into it (Kali ships
# both), and the modesetting driver flips without damage there: the panel
# would freeze on the first frame. Install the fbdev device for the panel
# whenever X11 sessions exist.
if [ -d /etc/X11 ] && [ -d /usr/share/xsessions ]; then
    FB=$(grep -l sunfounder /sys/class/graphics/fb*/name 2>/dev/null | head -1 |
         sed 's#/sys/class/graphics/\(fb[0-9]*\)/name#/dev/\1#')
    if [ -z "$FB" ]; then
        # module may not be loaded yet; the vc4 GPU usually owns fb0
        if grep -qs vc4 /sys/class/graphics/fb0/name; then FB=/dev/fb1; else FB=/dev/fb0; fi
    fi
    mkdir -p /etc/X11/xorg.conf.d
    cat > /etc/X11/xorg.conf.d/20-sunfounder-tft-x11.conf <<EOF
Section "Device"
    Identifier "SunFounder TFT panel"
    Driver     "fbdev"
    Option     "fbdev" "$FB"
EndSection
EOF
    # the index above is only right for this boot: resolve it again on every
    # start, otherwise X dies with "no screens found" once the GPU creates a
    # framebuffer first (a rotation change is enough to flip the numbering)
    install -m 755 "$SRC/tools/sf-tft-x11-fb" /usr/local/sbin/sf-tft-x11-fb
    install -m 644 "$SRC/tools/sunfounder-tft-x11fb.service" \
        /etc/systemd/system/sunfounder-tft-x11fb.service
    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl enable sunfounder-tft-x11fb.service >/dev/null 2>&1 || true
    ok "X11 fallback installed (fbdev $FB, single display)"
fi
ok "sf-tft and touch-calibrate installed"

if grep -q '^dtoverlay=sunfounder-tft35ips' "$CONFIG_TXT"; then
    CURRENT_LINE="$(grep '^dtoverlay=sunfounder-tft35ips' "$CONFIG_TXT" | tail -1)"
    if [ "$CURRENT_LINE" = "$OVERLAY_LINE" ]; then
        ok "$OVERLAY_LINE already enabled"
    else
        cp "$CONFIG_TXT" "$CONFIG_TXT.bak-$(date +%Y%m%d%H%M%S)"
        sed -i "s|^dtoverlay=sunfounder-tft35ips.*|$OVERLAY_LINE|" "$CONFIG_TXT"
        ok "updated config.txt: $OVERLAY_LINE"
    fi
else
    cp "$CONFIG_TXT" "$CONFIG_TXT.bak-$(date +%Y%m%d%H%M%S)"
    printf '%s\n' "$OVERLAY_LINE" >> "$CONFIG_TXT"
    ok "added $OVERLAY_LINE to $CONFIG_TXT"
fi

# the tools are installed under /usr/local, the clone is no longer needed
rm -rf "$SRC"

echo
ok "Install finished. Reboot to apply the driver."
echo "   Panel: $PANEL_NAME"
echo "   Touch calibration opens automatically on the first desktop login."
echo "   Check with:  sf-tft doctor"
echo "   Calibrate:   sf-tft calibrate"
echo "   Uninstall:   sudo sf-tft uninstall"
echo "   Dual display (RetroPie): sudo sf-tft mirror on"

if [ -z "${TFT35IPS_NO_REBOOT_PROMPT:-}" ] && [ -r /dev/tty ]; then
    read -r -p "Reboot now? (y/n) " -n 1 REPLY < /dev/tty || true
    echo
    case "$REPLY" in
        [Yy]) echo "Rebooting..."; sleep 1; reboot ;;
        *) echo "Skipping reboot." ;;
    esac
fi
