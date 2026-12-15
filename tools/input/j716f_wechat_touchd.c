#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>

/* XInput2 constants (from X11/extensions/XI2.h) */
#define XIAllDevices        0
#define XIAllMasterDevices  1
#define XIAnyModifier       (1U << 31)
#define XIAcceptTouch       6
#define XIRejectTouch       7

#define XI_TouchBegin       18
#define XI_TouchUpdate      19
#define XI_TouchEnd         20

#define DRAG_START_PX       10.0
#define SCROLL_STEP_PX      18.0
#define TITLEBAR_SKIP_PX    44.0
#define SCROLLBAR_SKIP_PX   24.0
#define ABS_MAX_VAL         65535

typedef struct {
    int            deviceid;
    int            mask_len;
    unsigned char *mask;
} xi_event_mask_t;

typedef struct {
    int modifiers;
    int status;
} xi_grab_modifiers_t;

typedef struct {
    int           type;
    unsigned long serial;
    Bool          send_event;
    Display      *display;
    int           extension;
    int           evtype;
    Time          time;
    int           deviceid;
    int           sourceid;
    int           detail;
    Window        root;
    Window        event;
    Window        child;
    double        root_x;
    double        root_y;
    double        event_x;
    double        event_y;
    int           flags;
} xi_device_event_t;

static int (*fn_XIQueryVersion)(Display *, int *, int *);
static int (*fn_XIGrabTouchBegin)(Display *, int, Window, Bool, xi_event_mask_t *, int, xi_grab_modifiers_t *);
static Status (*fn_XIAllowTouchEvents)(Display *, int, unsigned int, Window, int);

static volatile sig_atomic_t g_running = 1;
static int g_xerr = 0;
static int g_uinput_fd = -1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static int x_err_handler(Display *dpy, XErrorEvent *ev) {
    (void)dpy;
    g_xerr = ev->error_code;
    return 0;
}

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen) return 1;
    }
    return 0;
}

/* --- Kernel uinput virtual wheel + absolute pointer --- */
static int ensure_uinput(void) {
    if (g_uinput_fd >= 0) return 0;

    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        static int warned = 0;
        if (!warned) {
            fprintf(stderr, "[wechat-touchd] cannot open /dev/uinput: %s\n", strerror(errno));
            fflush(stderr);
            warned = 1;
        }
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);

    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_ABSBIT, ABS_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
#ifdef REL_WHEEL_HI_RES
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL_HI_RES);
#endif

    struct uinput_abs_setup abs_x = {0};
    abs_x.code = ABS_X;
    abs_x.absinfo.minimum = 0;
    abs_x.absinfo.maximum = ABS_MAX_VAL;
    ioctl(fd, UI_ABS_SETUP, &abs_x);

    struct uinput_abs_setup abs_y = {0};
    abs_y.code = ABS_Y;
    abs_y.absinfo.minimum = 0;
    abs_y.absinfo.maximum = ABS_MAX_VAL;
    ioctl(fd, UI_ABS_SETUP, &abs_y);

    struct uinput_setup usetup = {0};
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor  = 0x1d6b;
    usetup.id.product = 0x716f;
    usetup.id.version = 1;
    snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "J716F WeChat Virtual Wheel");

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "[wechat-touchd] uinput setup failed: %s\n", strerror(errno));
        fflush(stderr);
        close(fd);
        return -1;
    }

    g_uinput_fd = fd;
    fprintf(stderr, "[wechat-touchd] created kernel uinput virtual wheel device\n");
    fflush(stderr);
    return 0;
}

static void uinput_emit(uint16_t type, uint16_t code, int32_t val) {
    struct input_event ie;
    memset(&ie, 0, sizeof(ie));
    ie.type  = type;
    ie.code  = code;
    ie.value = val;
    ssize_t r = write(g_uinput_fd, &ie, sizeof(ie));
    (void)r;
}

static void uinput_move_abs(Display *dpy, double rx, double ry) {
    if (ensure_uinput() < 0) return;
    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr);
    int sh = DisplayHeight(dpy, scr);
    if (sw <= 0) sw = 2560;
    if (sh <= 0) sh = 1600;

    int32_t ax = (int32_t)llround((rx / (double)sw) * ABS_MAX_VAL);
    int32_t ay = (int32_t)llround((ry / (double)sh) * ABS_MAX_VAL);
    if (ax < 0) ax = 0;
    if (ax > ABS_MAX_VAL) ax = ABS_MAX_VAL;
    if (ay < 0) ay = 0;
    if (ay > ABS_MAX_VAL) ay = ABS_MAX_VAL;

    uinput_emit(EV_ABS, ABS_X, ax);
    uinput_emit(EV_ABS, ABS_Y, ay);
    uinput_emit(EV_SYN, SYN_REPORT, 0);
}

static void uinput_scroll(int dir) {
    /* dir: +1 = scroll up (wheel up), -1 = scroll down (wheel down) */
    if (ensure_uinput() < 0) return;
#ifdef REL_WHEEL_HI_RES
    uinput_emit(EV_REL, REL_WHEEL_HI_RES, dir * 120);
#endif
    uinput_emit(EV_REL, REL_WHEEL, dir);
    uinput_emit(EV_SYN, SYN_REPORT, 0);
}

/* --- X11 WeChat window tracking --- */
#define MAX_GRABBED 32
static Window g_grabbed[MAX_GRABBED];
static int    g_grabbed_cnt = 0;

static int is_grabbed(Window w) {
    for (int i = 0; i < g_grabbed_cnt; i++) {
        if (g_grabbed[i] == w) return 1;
    }
    return 0;
}

static void add_grabbed(Window w) {
    if (is_grabbed(w) || g_grabbed_cnt >= MAX_GRABBED) return;
    g_grabbed[g_grabbed_cnt++] = w;
}

static void remove_grabbed(Window w) {
    for (int i = 0; i < g_grabbed_cnt; i++) {
        if (g_grabbed[i] == w) {
            g_grabbed[i] = g_grabbed[--g_grabbed_cnt];
            return;
        }
    }
}

static int is_wechat_window(Display *dpy, Window w) {
    XWindowAttributes wa;
    g_xerr = 0;
    if (!XGetWindowAttributes(dpy, w, &wa) || g_xerr)
        return 0;
    if (wa.map_state != IsViewable || wa.width < 200 || wa.height < 200)
        return 0;

    XClassHint ch;
    memset(&ch, 0, sizeof(ch));
    g_xerr = 0;
    int ok = 0;
    if (XGetClassHint(dpy, w, &ch) && !g_xerr) {
        if (str_contains_ci(ch.res_name, "wechat") || str_contains_ci(ch.res_class, "wechat"))
            ok = 1;
        if (ch.res_name) XFree(ch.res_name);
        if (ch.res_class) XFree(ch.res_class);
    }
    return ok;
}

static void grab_window_touch(Display *dpy, Window w) {
    if (is_grabbed(w)) return;
    unsigned char mask_bits[4] = {0};
    mask_bits[XI_TouchBegin >> 3]  |= (1u << (XI_TouchBegin & 7));
    mask_bits[XI_TouchUpdate >> 3] |= (1u << (XI_TouchUpdate & 7));
    mask_bits[XI_TouchEnd >> 3]    |= (1u << (XI_TouchEnd & 7));

    xi_event_mask_t mask;
    mask.deviceid = XIAllMasterDevices;
    mask.mask_len = sizeof(mask_bits);
    mask.mask     = mask_bits;

    xi_grab_modifiers_t mod;
    mod.modifiers = (int)XIAnyModifier;
    mod.status    = 0;

    g_xerr = 0;
    int nfail = fn_XIGrabTouchBegin(dpy, XIAllMasterDevices, w, False, &mask, 1, &mod);
    XSync(dpy, False);
    if (nfail == 0 && !g_xerr) {
        add_grabbed(w);
        fprintf(stderr, "[wechat-touchd] grabbed touch on window 0x%lx\n", (unsigned long)w);
        fflush(stderr);
    }
}

static void scan_wechat_windows(Display *dpy, Window root) {
    Window r_ret, p_ret;
    Window *children = NULL;
    unsigned int nchild = 0;

    g_xerr = 0;
    if (!XQueryTree(dpy, root, &r_ret, &p_ret, &children, &nchild) || g_xerr)
        return;

    for (int i = g_grabbed_cnt - 1; i >= 0; i--) {
        XWindowAttributes wa;
        g_xerr = 0;
        if (!XGetWindowAttributes(dpy, g_grabbed[i], &wa) || g_xerr || wa.map_state != IsViewable)
            remove_grabbed(g_grabbed[i]);
    }

    for (unsigned int i = 0; i < nchild; i++) {
        Window w = children[i];
        if (is_wechat_window(dpy, w)) {
            grab_window_touch(dpy, w);
            continue;
        }
        Window r2, p2, *sub = NULL;
        unsigned int nsub = 0;
        g_xerr = 0;
        if (XQueryTree(dpy, w, &r2, &p2, &sub, &nsub) && !g_xerr && sub) {
            for (unsigned int j = 0; j < nsub; j++) {
                if (is_wechat_window(dpy, sub[j]))
                    grab_window_touch(dpy, sub[j]);
            }
            XFree(sub);
        }
    }
    if (children) XFree(children);
}

typedef struct {
    int          active;
    int          decided; /* 0=pending, 1=accepted(scroll), -1=rejected */
    int          deviceid;
    unsigned int touchid;
    Window       win;
    double       start_x, start_y;
    double       last_y;
    double       accum_y;
} active_touch_t;

static active_touch_t g_t = {0};

static void handle_xi_touch(Display *dpy, const xi_device_event_t *ev) {
    if (ev->evtype == XI_TouchBegin) {
        if (g_t.active) {
            if (g_t.decided == 0)
                fn_XIAllowTouchEvents(dpy, g_t.deviceid, g_t.touchid, g_t.win, XIRejectTouch);
            fn_XIAllowTouchEvents(dpy, ev->deviceid, (unsigned int)ev->detail, ev->event, XIRejectTouch);
            XFlush(dpy);
            g_t.active = 0;
            g_t.decided = 0;
            return;
        }

        XWindowAttributes wa;
        int ww = 1600;
        g_xerr = 0;
        if (XGetWindowAttributes(dpy, ev->event, &wa) && !g_xerr)
            ww = wa.width;

        if (ev->event_y < TITLEBAR_SKIP_PX || ev->event_x > (ww - SCROLLBAR_SKIP_PX)) {
            fn_XIAllowTouchEvents(dpy, ev->deviceid, (unsigned int)ev->detail, ev->event, XIRejectTouch);
            XFlush(dpy);
            return;
        }

        g_t.active   = 1;
        g_t.decided  = 0;
        g_t.deviceid = ev->deviceid;
        g_t.touchid  = (unsigned int)ev->detail;
        g_t.win      = ev->event;
        g_t.start_x  = ev->event_x;
        g_t.start_y  = ev->event_y;
        g_t.last_y   = ev->event_y;
        g_t.accum_y  = 0.0;
        return;
    }

    if (!g_t.active || (unsigned int)ev->detail != g_t.touchid)
        return;

    if (ev->evtype == XI_TouchUpdate) {
        if (g_t.decided < 0)
            return;

        double dx = ev->event_x - g_t.start_x;
        double dy = ev->event_y - g_t.start_y;
        double step_y = ev->event_y - g_t.last_y;
        g_t.last_y = ev->event_y;

        if (g_t.decided == 0) {
            if (hypot(dx, dy) < DRAG_START_PX)
                return;
            if (fabs(dx) > fabs(dy) * 1.5) {
                g_t.decided = -1;
                fn_XIAllowTouchEvents(dpy, g_t.deviceid, g_t.touchid, g_t.win, XIRejectTouch);
                XFlush(dpy);
                return;
            }
            g_t.decided = 1;
            g_t.accum_y = dy;
            fn_XIAllowTouchEvents(dpy, g_t.deviceid, g_t.touchid, g_t.win, XIAcceptTouch);
            XFlush(dpy);
            /* Move real pointer to finger position via uinput so wheel hits the chat pane */
            uinput_move_abs(dpy, ev->root_x, ev->root_y);
        } else {
            g_t.accum_y += step_y;
        }

        while (g_t.accum_y <= -SCROLL_STEP_PX) {
            g_t.accum_y += SCROLL_STEP_PX;
            uinput_scroll(-1); /* finger up -> scroll down */
        }
        while (g_t.accum_y >= SCROLL_STEP_PX) {
            g_t.accum_y -= SCROLL_STEP_PX;
            uinput_scroll(+1); /* finger down -> scroll up */
        }
        return;
    }

    if (ev->evtype == XI_TouchEnd) {
        if (g_t.decided == 0) {
            fn_XIAllowTouchEvents(dpy, g_t.deviceid, g_t.touchid, g_t.win, XIRejectTouch);
            XFlush(dpy);
        }
        g_t.active  = 0;
        g_t.decided = 0;
    }
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    void *h_xi = dlopen("libXi.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!h_xi) {
        fprintf(stderr, "[wechat-touchd] failed to load libXi.so.6\n");
        return 1;
    }
    fn_XIQueryVersion     = dlsym(h_xi, "XIQueryVersion");
    fn_XIGrabTouchBegin   = dlsym(h_xi, "XIGrabTouchBegin");
    fn_XIAllowTouchEvents = dlsym(h_xi, "XIAllowTouchEvents");
    if (!fn_XIQueryVersion || !fn_XIGrabTouchBegin || !fn_XIAllowTouchEvents) {
        fprintf(stderr, "[wechat-touchd] missing XI2 symbols\n");
        return 1;
    }

    ensure_uinput();

    Display *dpy = NULL;
    for (int tries = 0; tries < 20 && g_running; tries++) {
        dpy = XOpenDisplay(NULL);
        if (dpy) break;
        sleep(1);
    }
    if (!dpy) {
        fprintf(stderr, "[wechat-touchd] cannot open X display\n");
        return 1;
    }

    XSetErrorHandler(x_err_handler);

    int xi_opcode = 0, xi_ev = 0, xi_err = 0;
    if (!XQueryExtension(dpy, "XInputExtension", &xi_opcode, &xi_ev, &xi_err)) {
        fprintf(stderr, "[wechat-touchd] XInputExtension unavailable\n");
        XCloseDisplay(dpy);
        return 1;
    }
    int maj = 2, min = 2;
    if (fn_XIQueryVersion(dpy, &maj, &min) != Success) {
        fprintf(stderr, "[wechat-touchd] XI2.2 unavailable\n");
        XCloseDisplay(dpy);
        return 1;
    }

    Window root = DefaultRootWindow(dpy);
    XSelectInput(dpy, root, SubstructureNotifyMask);
    scan_wechat_windows(dpy, root);

    int xfd = ConnectionNumber(dpy);
    fprintf(stderr, "[wechat-touchd] running (XI %d.%d, uinput=%s)\n",
            maj, min, (g_uinput_fd >= 0) ? "ready" : "pending-perm");
    fflush(stderr);

    while (g_running) {
        while (XPending(dpy) > 0) {
            XEvent xev;
            XNextEvent(dpy, &xev);
            if (xev.type == GenericEvent && xev.xcookie.extension == xi_opcode) {
                if (XGetEventData(dpy, &xev.xcookie)) {
                    const xi_device_event_t *xi = (const xi_device_event_t *)xev.xcookie.data;
                    if (xi->evtype == XI_TouchBegin || xi->evtype == XI_TouchUpdate || xi->evtype == XI_TouchEnd)
                        handle_xi_touch(dpy, xi);
                    XFreeEventData(dpy, &xev.xcookie);
                }
            } else if (xev.type == MapNotify || xev.type == CreateNotify || xev.type == DestroyNotify) {
                scan_wechat_windows(dpy, root);
            }
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(xfd, &rfds);
        struct timeval tv = { 2, 0 };
        int ret = select(xfd + 1, &rfds, NULL, NULL, &tv);
        if (ret == 0) {
            scan_wechat_windows(dpy, root);
            if (g_uinput_fd < 0) ensure_uinput();
        }
    }

    if (g_uinput_fd >= 0) {
        ioctl(g_uinput_fd, UI_DEV_DESTROY);
        close(g_uinput_fd);
    }
    XCloseDisplay(dpy);
    return 0;
}
