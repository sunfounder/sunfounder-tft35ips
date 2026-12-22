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
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "bcm_host.h"
#include "interface/vmcs_host/vc_dispmanx.h"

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
    DISPMANX_MODEINFO_T info;
    if (vc_dispmanx_display_get_info(disp, &info) != 0 || info.width == 0) {
        fprintf(stderr, "sf-tft-mirror: cannot query the HDMI display\n");
        return 8;
    }
    int w = info.width, h = info.height;
    if (w % OW != 0 || h / (w / OW) > OH) {
        fprintf(stderr, "sf-tft-mirror: HDMI is %dx%d; run 'sf-tft mirror on' and reboot "
                        "(480x320 is the supported mirror baseline)\n", w, h);
        return 8;
    }
    uint32_t dummy = 0;
    DISPMANX_RESOURCE_HANDLE_T sres = vc_dispmanx_resource_create(VC_IMAGE_RGBA32, w, h, &dummy);
    if (!sres) { fprintf(stderr, "sf-tft-mirror: snapshot resource allocation failed\n"); return 9; }
    uint8_t *sbuf = malloc((size_t)w * h * 4);
    uint8_t *prev = calloc(1, dumb.size);
    if (!sbuf || !prev) { fprintf(stderr, "sf-tft-mirror: out of memory\n"); return 9; }
    int factor = w / OW;
    int sh = h / factor;
    int top = (OH - sh) / 2;
    printf("sf-tft-mirror: %s %dx%d -> HDMI %dx%d (scale 1/%d), %dx%d panel\n",
           card, mode.hdisplay, mode.vdisplay, w, h, factor, OW, OH);

    struct timespec t0, t1, ta, tb, tc, td, te, ts = { .tv_nsec = 4000000L };
    double acc_snap = 0, acc_conv = 0, acc_dirty = 0, acc_sleep = 0;
    int frames = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &ta);
        int r = vc_dispmanx_snapshot(disp, sres, 0);
        if (r != 0) { fprintf(stderr, "sf-tft-mirror: snapshot failed (%d)\n", r); break; }
        VC_RECT_T rect;
        vc_dispmanx_rect_set(&rect, 0, 0, w, h);
        r = vc_dispmanx_resource_read_data(sres, &rect, sbuf, w * 4);
        if (r != 0) { fprintf(stderr, "sf-tft-mirror: snapshot read failed (%d)\n", r); break; }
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
        clock_gettime(CLOCK_MONOTONIC, &tc);
        if (maxx >= 0) {
            drmModeClip clip = { .x1 = minx, .y1 = miny, .x2 = maxx + 1, .y2 = maxy + 1 };
            r = drmModeDirtyFB(fd, fb_id, &clip, 1);
            if (r) fprintf(stderr, "sf-tft-mirror: dirtyfb failed %d (%s)\n", r, strerror(errno));
        }
        clock_gettime(CLOCK_MONOTONIC, &td);
        frames++;
        if (maxframes && frames >= maxframes) break;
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
    vc_dispmanx_resource_delete(sres);
    vc_dispmanx_display_close(disp);
    bcm_host_deinit();
    return 1; /* let systemd restart it on failure */
}
