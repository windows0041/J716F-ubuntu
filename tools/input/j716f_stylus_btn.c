#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#define MENU_WINDOW_MS 5000
#define PEN_MAX_X      2559
#define PEN_MAX_Y      1599

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int find_pen_device(char *out_path, size_t out_len) {
    DIR *dir = opendir("/dev/input");
    if (!dir) return -1;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0)
            continue;
        char path[512];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;

        char name[256] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
            if (strstr(name, "Goodix Active Pen") || strstr(name, "Active Pen") || strstr(name, "Stylus")) {
                snprintf(out_path, out_len, "%.*s", (int)(out_len - 1), path);
                closedir(dir);
                return fd;
            }
        }
        close(fd);
    }
    closedir(dir);
    return -1;
}

static int create_virtual_pointer(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "[stylus-btn] cannot open /dev/uinput (ptr): %s\n", strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);

    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_ABSBIT, ABS_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    struct uinput_abs_setup ax = {0};
    ax.code = ABS_X;
    ax.absinfo.minimum = 0;
    ax.absinfo.maximum = PEN_MAX_X;
    ioctl(fd, UI_ABS_SETUP, &ax);

    struct uinput_abs_setup ay = {0};
    ay.code = ABS_Y;
    ay.absinfo.minimum = 0;
    ay.absinfo.maximum = PEN_MAX_Y;
    ioctl(fd, UI_ABS_SETUP, &ay);

    struct uinput_setup usetup = {0};
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor  = 0x1d6b;
    usetup.id.product = 0x7171;
    usetup.id.version = 1;
    snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "J716F Stylus Virtual Pointer");

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_virtual_keyboard(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) return -1;

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTCTRL);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTSHIFT);
    ioctl(fd, UI_SET_KEYBIT, KEY_V);

    struct uinput_setup usetup = {0};
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor  = 0x1d6b;
    usetup.id.product = 0x7172;
    usetup.id.version = 1;
    snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "J716F Stylus Virtual Keyboard");

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void emit_key(int fd, uint16_t code, int32_t value) {
    struct input_event ie[2];
    memset(ie, 0, sizeof(ie));
    ie[0].type  = EV_KEY;
    ie[0].code  = code;
    ie[0].value = value;
    ie[1].type  = EV_SYN;
    ie[1].code  = SYN_REPORT;
    ie[1].value = 0;
    ssize_t r = write(fd, ie, sizeof(ie));
    (void)r;
}

static void emit_abs_pos(int pfd_u, int x, int y) {
    if (x < 0 || y < 0) return;
    if (x > PEN_MAX_X) x = PEN_MAX_X;
    if (y > PEN_MAX_Y) y = PEN_MAX_Y;
    struct input_event ie[3];
    memset(ie, 0, sizeof(ie));
    ie[0].type  = EV_ABS;
    ie[0].code  = ABS_X;
    ie[0].value = x;
    ie[1].type  = EV_ABS;
    ie[1].code  = ABS_Y;
    ie[1].value = y;
    ie[2].type  = EV_SYN;
    ie[2].code  = SYN_REPORT;
    ie[2].value = 0;
    ssize_t r = write(pfd_u, ie, sizeof(ie));
    (void)r;
}

static void emit_ctrl_shift_v(int kfd) {
    emit_key(kfd, KEY_LEFTCTRL, 1);
    emit_key(kfd, KEY_LEFTSHIFT, 1);
    emit_key(kfd, KEY_V, 1);
    usleep(12000);
    emit_key(kfd, KEY_V, 0);
    emit_key(kfd, KEY_LEFTSHIFT, 0);
    emit_key(kfd, KEY_LEFTCTRL, 0);
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int ptr_fd = -1, kbd_fd = -1;
    while (g_running && (ptr_fd < 0 || kbd_fd < 0)) {
        if (ptr_fd < 0) ptr_fd = create_virtual_pointer();
        if (kbd_fd < 0) kbd_fd = create_virtual_keyboard();
        if (ptr_fd < 0 || kbd_fd < 0) sleep(2);
    }
    if (ptr_fd < 0 || kbd_fd < 0) return 1;

    fprintf(stderr, "[stylus-btn] virtual pointer + keyboard created\n");
    fflush(stderr);

    while (g_running) {
        char path[256] = {0};
        int pfd = find_pen_device(path, sizeof(path));
        if (pfd < 0) {
            sleep(2);
            continue;
        }
        fprintf(stderr, "[stylus-btn] watching %s (passive, abs-synced)\n", path);
        fflush(stderr);

        int cur_x = -1, cur_y = -1;
        uint64_t menu_deadline = 0;

        while (g_running) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(pfd, &rfds);
            struct timeval tv = { 2, 0 };

            int sret = select(pfd + 1, &rfds, NULL, NULL, &tv);
            if (sret < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (sret == 0) continue;

            struct input_event ev;
            ssize_t n = read(pfd, &ev, sizeof(ev));
            if (n != (ssize_t)sizeof(ev)) {
                if (n < 0 && errno == EINTR) continue;
                break;
            }

            if (ev.type == EV_ABS) {
                if (ev.code == ABS_X) cur_x = ev.value;
                else if (ev.code == ABS_Y) cur_y = ev.value;
            } else if (ev.type == EV_KEY && (ev.value == 0 || ev.value == 1)) {
                if (ev.code == BTN_STYLUS) {
                    /* Upper side button (331): sync pointer to pen position & emit right-click */
                    if (ev.value == 0) {
                        usleep(25000);
                        emit_abs_pos(ptr_fd, cur_x, cur_y);
                        usleep(10000);
                        emit_key(ptr_fd, BTN_RIGHT, 1);
                        usleep(15000);
                        emit_key(ptr_fd, BTN_RIGHT, 0);
                        menu_deadline = now_ms() + MENU_WINDOW_MS;
                    }
                } else if (ev.code == BTN_STYLUS2) {
                    /* Lower side button (332): confirm menu item if menu open, else Ctrl+Shift+V paste */
                    if (ev.value == 1) {
                        if (menu_deadline && now_ms() < menu_deadline) {
                            emit_abs_pos(ptr_fd, cur_x, cur_y);
                            usleep(8000);
                            emit_key(ptr_fd, BTN_LEFT, 1);
                            usleep(15000);
                            emit_key(ptr_fd, BTN_LEFT, 0);
                            menu_deadline = 0;
                        } else {
                            emit_ctrl_shift_v(kbd_fd);
                        }
                    }
                } else if (ev.code == BTN_TOOL_PEN && ev.value == 0) {
                    menu_deadline = 0;
                }
            }
        }
        close(pfd);
        if (g_running) sleep(1);
    }

    ioctl(ptr_fd, UI_DEV_DESTROY);
    ioctl(kbd_fd, UI_DEV_DESTROY);
    close(ptr_fd);
    close(kbd_fd);
    return 0;
}
