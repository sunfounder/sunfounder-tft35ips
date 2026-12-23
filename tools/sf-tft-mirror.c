/*
 * sf-tft-mirror — RetroPie mirror for the SunFounder 3.5" IPS TFT.
 *
 * On RetroPie (Raspbian 10 / kernel 5.10 / vc4-fkms-v3d) EmulationStation
 * renders on the vc4 HDMI card and does not touch fb0. The composed HDMI
 * picture is available through the firmware snapshot API (dispmanx).
 *
 * This daemon takes that snapshot, converts it to RGB565 and drives the
 * SunFounder panel through its own DRM card:
 *   - the mode is set once with drmModeSetCrtc;
 *   - only the bounding box of pixels that changed since the previous frame
 *     is sent as damage with drmModeDirtyFB (so a static menu costs no SPI).
 *
 * Expected display mode: 480x320 (set by `sf-tft mirror on`, which writes the
 * hdmi_cvt block in config.txt). Larger modes are area-averaged down to 480
 * wide and letterboxed, provided width is a multiple of 480.
 *
 * Build (on the Pi, needs libdrm-dev and the VC4 userland headers):
 *   gcc -O2 -I/usr/include/libdrm -I/opt/vc/include \
 *       -I/opt/vc/include/interface/vmcs_host/linux \
 *       -o sf-tft-mirror sf-tft-mirror.c -ldrm -L/opt/vc/lib \
 *       -lbcm_host -lvchiq_arm -lvcos -lpthread -lrt
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "bcm_host.h"
#include "interface/vmcs_host/vc_dispmanx.h"
#include "sf-tft-fallback.h"

#define OW 480
#define OH 320

static double tsdiff(struct timespec a, struct timespec b)
{
    return (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
}

static uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static int find_panel_card(char *path, size_t len)
{
    for (int n = 0; n < 10; n++) {
        char probe[128];
        snprintf(probe, sizeof(probe), "/sys/class/drm/card%d-SPI-1", n);
        if (access(probe, F_OK) == 0) {
            snprintf(path, len, "/dev/dri/card%d", n);
            return 0;
        }
    }
    return -1;
}


/* R8: is an HDMI connector connected right now? */
static int hdmi_connected(void)
{
    DIR *d = opendir("/sys/class/drm");
    struct dirent *de;
    int found = 0, saw_hdmi = 0;
    if (!d)
        return 1; /* cannot tell; let the display query decide */
    while ((de = readdir(d))) {
        if (!strstr(de->d_name, "HDMI"))
            continue;
        saw_hdmi = 1;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/status", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        char st[32] = { 0 };
        if (fgets(st, sizeof(st), f) && strncmp(st, "connected", 9) == 0)
            found = 1;
        fclose(f);
        if (found)
            break;
    }
    closedir(d);
    if (!saw_hdmi)
        return 1; /* no DRM HDMI connector (Pi 3 RetroPie uses the legacy
                   * dispmanx stack, vc4 KMS is pi4-only): let the dispmanx
                   * display query decide instead */
    return found;
}

/* R8: draw the built-in "HDMI NOT DETECTED" screen into the panel buffer. */
static void fill_fallback(uint8_t *fb, unsigned pitch)
{
    size_t n = sizeof(sf_tft_fallback_rle) / sizeof(sf_tft_fallback_rle[0]);
    int x = 0, y = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned run = sf_tft_fallback_rle[i] >> 16;
        uint16_t c = (uint16_t)(sf_tft_fallback_rle[i] & 0xffff);
        for (unsigned k = 0; k < run; k++) {
            uint16_t *row = (uint16_t *)(fb + (size_t)y * pitch);
            row[x] = c;
            if (++x >= OW) { x = 0; y++; }
        }
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    int stats = getenv("SF_TFT_MIRROR_STATS") != NULL;
    const char *envmax = getenv("SF_TFT_MIRROR_FRAMES");
    int maxframes = envmax ? atoi(envmax) : 0;

    char card[64];
    if (find_panel_card(card, sizeof(card)) != 0) {
        fprintf(stderr, "sf-tft-mirror: no sunfounder SPI DRM card found\n");
        return 1;
    }
    int fd = open(card, O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open DRM card"); return 1; }
    /*
     * RetroArch's KMS context enumerates /dev/dri and picks the first card
     * that has a connected connector - this one (480x320).  It then hands
     * our fd to Mesa, which tries to load a DRI driver named after our
     * driver and crashes.  This daemon runs as root: make the node root-only
     * so other user-space KMS clients skip it.  (The mode is reset to the
     * udev default on reboot; the service re-applies it when it starts.)
     */
    if (fchmod(fd, 0600) != 0)
        fprintf(stderr, "sf-tft-mirror: warning: could not restrict %s: %s\n", card, strerror(errno));
    drmModeRes *res = drmModeGetResources(fd);
    if (!res) { perror("DRM resources"); return 1; }
    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes)
            conn = c;
        else if (c)
            drmModeFreeConnector(c);
    }
    if (!conn) { fprintf(stderr, "sf-tft-mirror: no connected panel connector\n"); return 2; }
    drmModeModeInfo mode = conn->modes[0];
    uint32_t crtc = 0;
    if (conn->encoder_id) {
        drmModeEncoder *e = drmModeGetEncoder(fd, conn->encoder_id);
        if (e) { crtc = e->crtc_id; drmModeFreeEncoder(e); }
    }
    if (!crtc) crtc = res->crtcs[0];

    struct drm_mode_create_dumb dumb = { .width = OW, .height = OH, .bpp = 16 };
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) < 0) { perror("create dumb"); return 3; }
    uint32_t fb_id;
    if (drmModeAddFB(fd, OW, OH, 16, 16, dumb.pitch, dumb.handle, &fb_id)) { perror("addfb"); return 4; }
    struct drm_mode_map_dumb mreq = { .handle = dumb.handle };
    if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) { perror("map dumb"); return 5; }
    uint8_t *fb = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mreq.offset);
    if (fb == MAP_FAILED) { perror("mmap"); return 6; }
    memset(fb, 0, dumb.size);
    if (drmModeSetCrtc(fd, crtc, fb_id, 0, 0, &conn->connector_id, 1, &mode) < 0) {
        perror("setcrtc");
        return 7;
    }

    bcm_host_init();
    DISPMANX_DISPLAY_HANDLE_T disp = vc_dispmanx_display_open(0);
    if (!disp) {
        fprintf(stderr, "sf-tft-mirror: cannot open the HDMI display (dispmanx)\n");
        return 8;
    }

    const struct timespec ts = { .tv_nsec = 4000000L };      /* mirror pacing */
    const struct timespec retry = { .tv_nsec = 500000000L }; /* fallback re-check */
    int fallback_shown = 0, force_full = 1, frames = 0;
    int w = 0, h = 0, factor = 0, sh = 0, top = 0;
    DISPMANX_RESOURCE_HANDLE_T sres = 0;
    uint8_t *sbuf = NULL, *prev = NULL;
    uint32_t dummy = 0;
    struct timespec t0, t1, ta, tb, tc, td, te;
    double acc_snap = 0, acc_conv = 0, acc_dirty = 0, acc_sleep = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    for (;;) {
        DISPMANX_MODEINFO_T info;
        int valid = !getenv("SF_TFT_MIRROR_FORCE_FALLBACK") && /* test hook */
                    hdmi_connected() &&
                    vc_dispmanx_display_get_info(disp, &info) == 0 &&
                    info.width >= OW && info.height >= OH &&
                    info.width % OW == 0 && info.width <= 8192 && info.height <= 8192 &&
                    info.height / (info.width / OW) <= OH;
        if (!valid) {
            /* ---- R8: no usable HDMI -> keep the panel lit with a fallback ---- */
            if (sres) {
                vc_dispmanx_resource_delete(sres); sres = 0;
                free(sbuf); sbuf = NULL; free(prev); prev = NULL; w = h = 0;
            }
            if (!fallback_shown) {
                fill_fallback(fb, dumb.pitch);
                __sync_synchronize();
                drmModeClip clip = { .x1 = 0, .y1 = 0, .x2 = OW, .y2 = OH };
                int rr = drmModeDirtyFB(fd, fb_id, &clip, 1);
                if (rr)
                    fprintf(stderr, "sf-tft-mirror: fallback dirtyfb failed %d (%s)\n", rr, strerror(errno));
                fallback_shown = 1;
                printf("sf-tft-mirror: HDMI not detected - showing the fallback screen on the panel\n");
            }
            frames++;
            if (maxframes && frames >= maxframes)
                break;
            nanosleep(&retry, NULL);
            continue;
        }
        if (w != (int)info.width || h != (int)info.height) {
            if (sres) {
                vc_dispmanx_resource_delete(sres); sres = 0;
                free(sbuf); sbuf = NULL; free(prev); prev = NULL;
            }
            w = info.width; h = info.height;
            factor = w / OW; sh = h / factor; top = (OH - sh) / 2;
            sres = vc_dispmanx_resource_create(VC_IMAGE_RGBA32, w, h, &dummy);
            sbuf = malloc((size_t)w * h * 4);
            prev = calloc(1, dumb.size);
            if (!sres || !sbuf || !prev) {
                fprintf(stderr, "sf-tft-mirror: snapshot allocation failed\n");
                return 9;
            }
            force_full = 1;
            printf("sf-tft-mirror: %s %dx%d -> HDMI %dx%d (scale 1/%d), %dx%d panel\n",
                   card, mode.hdisplay, mode.vdisplay, w, h, factor, OW, OH);
        }
        if (fallback_shown) {
            fallback_shown = 0;
            printf("sf-tft-mirror: HDMI is back - resuming mirror\n");
        }

        clock_gettime(CLOCK_MONOTONIC, &ta);
        int r = vc_dispmanx_snapshot(disp, sres, 0);
        if (r == 0) {
            VC_RECT_T rect;
            vc_dispmanx_rect_set(&rect, 0, 0, w, h);
            r = vc_dispmanx_resource_read_data(sres, &rect, sbuf, w * 4);
        }
        if (r != 0) {
            /* HDMI went away mid-snapshot: drop to the fallback path next loop */
            fprintf(stderr, "sf-tft-mirror: snapshot failed (%d), HDMI lost?\n", r);
            vc_dispmanx_resource_delete(sres); sres = 0;
            free(sbuf); sbuf = NULL; free(prev); prev = NULL; w = h = 0;
            nanosleep(&retry, NULL);
            continue;
        }
        clock_gettime(CLOCK_MONOTONIC, &tb);
        for (int y = 0; y < sh; y++) {
            uint16_t *row = (uint16_t *)(fb + (size_t)(y + top) * dumb.pitch);
            for (int x = 0; x < OW; x++) {
                unsigned long sr = 0, sg = 0, sb = 0;
                for (int dy = 0; dy < factor; dy++) {
                    const uint8_t *p = sbuf + (((size_t)y * factor + dy) * w + x * factor) * 4;
                    /* dispmanx VC_IMAGE_RGBA32 is byte order R,G,B,A */
                    for (int dx = 0; dx < factor; dx++) {
                        sr += p[dx * 4 + 0];
                        sg += p[dx * 4 + 1];
                        sb += p[dx * 4 + 2];
                    }
                }
                unsigned long n = (unsigned long)factor * factor;
                row[x] = rgb565(sr / n, sg / n, sb / n);
            }
        }
        __sync_synchronize();
        /* Only send what changed: the bounding box of differing RGB565 pixels
         * becomes the damage clip for drmModeDirtyFB. */
        int minx = OW, miny = OH, maxx = -1, maxy = -1;
        for (int y = 0; y < OH; y++) {
            uint16_t *row = (uint16_t *)(fb + (size_t)y * dumb.pitch);
            uint16_t *prow = (uint16_t *)(prev + (size_t)y * dumb.pitch);
            for (int x = 0; x < OW; x++) {
                if (row[x] != prow[x]) {
                    prow[x] = row[x];
                    if (x < minx) minx = x;
                    if (x > maxx) maxx = x;
                    if (y < miny) miny = y;
                    if (y > maxy) maxy = y;
                }
            }
        }
        if (force_full) { /* first frame after start/fallback: repaint everything */
            minx = 0; miny = 0; maxx = OW - 1; maxy = OH - 1;
            force_full = 0;
        }
        clock_gettime(CLOCK_MONOTONIC, &tc);
        if (maxx >= 0) {
            drmModeClip clip = { .x1 = minx, .y1 = miny, .x2 = maxx + 1, .y2 = maxy + 1 };
            r = drmModeDirtyFB(fd, fb_id, &clip, 1);
            if (r)
                fprintf(stderr, "sf-tft-mirror: dirtyfb failed %d (%s)\n", r, strerror(errno));
        }
        clock_gettime(CLOCK_MONOTONIC, &td);
        frames++;
        if (maxframes && frames >= maxframes)
            break;
        nanosleep(&ts, NULL);
        clock_gettime(CLOCK_MONOTONIC, &te);
        if (stats) {
            acc_snap += tsdiff(ta, tb); acc_conv += tsdiff(tb, tc);
            acc_dirty += tsdiff(tc, td); acc_sleep += tsdiff(td, te);
            if ((frames % 100) == 0) {
                clock_gettime(CLOCK_MONOTONIC, &t1);
                double dt = tsdiff(t0, t1);
                printf("frames %d in %.1fs (%.2f fps) | ms/frame: snap+read %.1f, convert %.1f, dirtyfb %.1f, sleep %.1f\n",
                       frames, dt, frames / dt, acc_snap * 1000 / frames, acc_conv * 1000 / frames,
                       acc_dirty * 1000 / frames, acc_sleep * 1000 / frames);
            }
        }
    }
    fprintf(stderr, "sf-tft-mirror: stopped after %d frames\n", frames);
    if (sres)
        vc_dispmanx_resource_delete(sres);
    vc_dispmanx_display_close(disp);
    bcm_host_deinit();
    return 0;
}
