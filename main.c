#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#include "termcompiz.h"
#include <ctype.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static App app;
static volatile sig_atomic_t stopping, resized;
static bool raw;
static int host_mouse = -1;
static double last_frame;
static const double overview_yaw = .48;

double monotime(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void cleanup(void)
{
    if (raw) {
        fputs("\033[0m\033[?1000l\033[?1002l\033[?1003l\033[?1006l\033[?2004l"
              "\033[?7h\033[?25h\033[?1049l",
              stdout);
        fflush(stdout);
        tcsetattr(STDIN_FILENO, TCSANOW, &app.cooked);
        raw = false;
    }
    sessions_close(&app);
    renderer_free();
}

_Noreturn void die(const char *message)
{
    perror(message);
    exit(EXIT_FAILURE);
}

static void on_signal(int sig)
{
    if (sig == SIGWINCH)
        resized = 1;
    else
        stopping = 1;
}

static void dimensions(void)
{
    struct winsize ws;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) < 0)
        die("terminal size");
    app.cols = ws.ws_col ? ws.ws_col : 80;
    app.rows = ws.ws_row ? ws.ws_row : 24;
}

static int face_at(double yaw)
{
    long turns = lround(yaw / QUARTER);
    return (int)((turns % FACES + FACES) % FACES);
}

static double near_yaw(int face, double current)
{
    const double circle = FACES * QUARTER;
    return current + remainder(face * QUARTER - current, circle);
}

static void sample(double now)
{
    if (!app.duration)
        return;
    double t = (now - app.started) / app.duration;
    if (t >= 1) {
        app.pose = app.to;
        app.duration = 0;
    } else {
        double ease = t * t * (3 - 2 * t);
        app.pose.yaw = app.from.yaw + (app.to.yaw - app.from.yaw) * ease;
        double arch = sin(2 * QUARTER * t);
        arch *= arch * app.lift;
        app.pose.pitch = app.from.pitch + (app.to.pitch - app.from.pitch) * ease + .39 * arch;
        double pull = app.from.pullback + (app.to.pullback - app.from.pullback) * ease;
        app.pose.pullback = pull + (1 - pull) * arch;
    }
    app.dirty = true;
}

static void animate(Pose target, double duration, double lift)
{
    double now = monotime();
    sample(now);
    app.from = app.pose;
    app.to = target;
    app.started = now;
    app.duration = duration;
    app.lift = lift;
    app.dirty = true;
}

static void select_face(int face)
{
    if (face == app.selected)
        return;
    if (!app.overview) {
        vterm_state_focus_out(vterm_obtain_state(app.shells[app.selected].vt));
        vterm_state_focus_in(vterm_obtain_state(app.shells[face].vt));
    }
    app.selected = face;
}

static void turn(int delta)
{
    app.dragging = false;
    select_face((app.selected + delta + FACES) % FACES);
    Pose goal = app.to;
    goal.yaw += delta * QUARTER;
    if (app.overview)
        animate(goal, .44, 0);
    else
        animate(goal, .74, 1);
}

static void turn_to(int face)
{
    int delta = face - app.selected;
    if (delta > FACES / 2)
        delta -= FACES;
    if (delta < -FACES / 2)
        delta += FACES;
    if (delta)
        turn(delta);
}

static void grab(void)
{
    app.origin = app.selected;
    vterm_state_focus_out(vterm_obtain_state(app.shells[app.selected].vt));
    app.overview = true;
    animate((Pose){near_yaw(app.selected, app.pose.yaw) + overview_yaw, .43, 1}, .42, 0);
}

static void enter_face(bool cancel)
{
    if (cancel && app.shells[app.origin].fd < 0)
        return;
    if (cancel)
        select_face(app.origin);
    Session *s = &app.shells[app.selected];
    if (s->fd < 0) {
        session_reap(s);
        session_open(&app, app.selected);
        if (s->fd < 0)
            return;
    }
    app.overview = app.dragging = false;
    vterm_state_focus_in(vterm_obtain_state(s->vt));
    animate((Pose){near_yaw(app.selected, app.pose.yaw), 0, 0}, .44, 0);
}

static void mouse_mode(void)
{
    int mode = app.overview ? VTERM_PROP_MOUSE_DRAG : app.shells[app.selected].mouse;
    if (mode == host_mouse)
        return;
    fputs("\033[?1000l\033[?1002l\033[?1003l", stdout);
    if (mode)
        printf("\033[?1006h\033[?%dh", mode == VTERM_PROP_MOUSE_CLICK  ? 1000
                                       : mode == VTERM_PROP_MOUSE_DRAG ? 1002
                                                                       : 1003);
    else
        fputs("\033[?1006l", stdout);
    fflush(stdout);
    host_mouse = mode;
}

static double clamp_tilt(double p) { return fmin(1.03, fmax(-.75, p)); }

static void mouse(int button, int x, int y, bool press)
{
    if (!app.overview) {
        Session *s = &app.shells[app.selected];
        if (!s->mouse || y >= app.rows - 1 || x < 0 || y < 0)
            return;
        VTermModifier mod = (button >> 2) & 7;
        vterm_mouse_move(s->vt, y, x, mod);
        if (!(button & 32)) {
            int b = (button & 64) ? 4 + (button & 1) : 1 + (button & 3);
            vterm_mouse_button(s->vt, b, press, mod);
            if (button & 64)
                vterm_mouse_button(s->vt, b, false, mod);
        }
        return;
    }
    if (button & 64) {
        if (press)
            turn(button & 1 ? 1 : -1);
        return;
    }
    if ((button & 3) != 0)
        return;
    if (!press) {
        if (app.dragging) {
            app.dragging = false;
            if (x == app.drag_x && y == app.drag_y) {
                int face = face_under_cursor(&app, x, y);
                if (face >= 0) {
                    select_face(face);
                    enter_face(false);
                    return;
                }
            }
            animate((Pose){near_yaw(app.selected, app.pose.yaw) + overview_yaw, app.pose.pitch, 1},
                    .27, 0);
        }
    } else if (!(button & 32)) {
        if (y == app.rows - 1 && x >= 0 && x < 16) {
            turn_to(x / 4);
            return;
        }
        if (y == 0 || y >= app.rows - 1)
            return;
        sample(monotime());
        app.duration = 0;
        app.dragging = true;
        app.drag_pose = app.pose;
        app.drag_x = x;
        app.drag_y = y;
    } else if (app.dragging) {
        app.pose.yaw = app.drag_pose.yaw + (app.drag_x - x) * 3.5 / app.cols;
        app.pose.pitch = clamp_tilt(app.drag_pose.pitch + (y - app.drag_y) * 2.4 / app.rows);
        app.pose.pullback = 1;
        app.to = app.pose;
        select_face(face_at(app.pose.yaw));
        app.dirty = true;
    }
}

// Keep ESC prefixes across reads. Paste is its own stream so pasted key
// bindings, including Ctrl+G, can never switch the receiving workspace.
static struct {
    char seq[96];
    size_t len;
    double deadline;
    bool paste;
    int paste_face;
} input;

static void plain(unsigned char ch)
{
    if (app.overview) {
        switch (ch) {
        case 'q':
        case 'Q':
            stopping = 1;
            break;
        case '\r':
        case '\n':
        case 7:
            enter_face(false);
            break;
        case 27:
            enter_face(true);
            break;
        case 'h':
        case 'H':
            turn(-1);
            break;
        case 'l':
        case 'L':
            turn(1);
            break;
        case '1':
        case '2':
        case '3':
        case '4':
            turn_to(ch - '1');
            break;
        }
    } else if (ch == 7)
        grab();
    else
        session_send(&app.shells[app.selected], (const char *)&ch, 1);
}

static void sequence(void)
{
    char *seq = input.seq;
    size_t n = input.len;
    Session *s = &app.shells[app.selected];
    seq[n] = 0;
    if (n == 1) {
        plain(27);
        return;
    }
    if (!strcmp(seq, "\033[200~")) {
        input.paste = true;
        input.paste_face = app.overview ? -1 : app.selected;
        if (input.paste_face >= 0)
            vterm_keyboard_start_paste(s->vt);
        return;
    }
    int b, x, y, consumed = 0;
    char action;
    if (sscanf(seq, "\033[<%3d;%5d;%5d%c%n", &b, &x, &y, &action, &consumed) == 4 &&
        consumed == (int)n && (action == 'M' || action == 'm')) {
        mouse(b, x - 1, y - 1, action == 'M');
        return;
    }
    char last = seq[n - 1];
    bool arrow = (seq[1] == '[' || seq[1] == 'O') && last >= 'A' && last <= 'D';
    if (arrow && n == 6 && !memcmp(seq, "\033[1;7", 5) && (last == 'C' || last == 'D')) {
        turn(last == 'C' ? 1 : -1);
        return;
    }
    if (arrow && n == 3) {
        if (app.overview) {
            if (last == 'D' || last == 'C')
                turn(last == 'C' ? 1 : -1);
            else {
                Pose goal = app.to;
                goal.pitch = clamp_tilt(goal.pitch + (last == 'A' ? .16 : -.16));
                animate(goal, .21, 0);
            }
        } else {
            static const VTermKey keys[] = {VTERM_KEY_UP, VTERM_KEY_DOWN, VTERM_KEY_RIGHT,
                                            VTERM_KEY_LEFT};
            vterm_keyboard_key(s->vt, keys[last - 'A'], VTERM_MOD_NONE);
        }
    } else if (!app.overview) {
        if (n == 3 && (seq[1] == '[' || seq[1] == 'O') && (last == 'H' || last == 'F'))
            vterm_keyboard_key(s->vt, last == 'H' ? VTERM_KEY_HOME : VTERM_KEY_END, VTERM_MOD_NONE);
        else
            session_send(s, seq, n);
    }
}

static void bytes(const char *data, size_t size)
{
    const char end[] = "\033[201~";
    for (size_t i = 0; i < size && !stopping; ++i) {
        unsigned char b = (unsigned char)data[i];
        if (input.paste) {
            Session *s = input.paste_face >= 0 ? &app.shells[input.paste_face] : NULL;
            if (b == (unsigned char)end[input.len]) {
                input.seq[input.len++] = (char)b;
                if (input.len == sizeof end - 1) {
                    if (s)
                        vterm_keyboard_end_paste(s->vt);
                    input.paste = false;
                    input.len = 0;
                }
            } else {
                if (s && input.len)
                    session_send(s, input.seq, input.len);
                input.len = 0;
                if (b == 27)
                    input.seq[input.len++] = (char)b;
                else if (s)
                    session_send(s, data + i, 1);
            }
        } else if (input.len || b == 27) {
            input.seq[input.len++] = (char)b;
            input.deadline = monotime() + .075;
            if (input.len == 1 || (input.len == 2 && (b == '[' || b == 'O')))
                continue;
            if (input.len == 2 || (b >= 0x40 && b <= 0x7e) || input.len == sizeof input.seq - 1) {
                sequence();
                input.len = 0;
            }
        } else
            plain(b);
    }
}

static void run(void)
{
    while (!stopping) {
        if (resized) {
            resized = 0;
            dimensions();
            for (int i = 0; i < FACES; ++i)
                session_resize(&app, &app.shells[i]);
            renderer_reset();
            app.dirty = true;
        }
        double now = monotime();
        if (input.len && !input.paste && now >= input.deadline) {
            sequence();
            input.len = 0;
        }
        if (!app.overview && app.shells[app.selected].fd < 0)
            grab();
        mouse_mode();
        sample(now);
        if (app.dirty && now - last_frame >= 1. / 35) {
            render(&app);
            app.dirty = false;
            last_frame = now;
        }

        struct pollfd fds[FACES + 1] = {{.fd = STDIN_FILENO, .events = POLLIN}};
        for (int i = 0; i < FACES; ++i) {
            Session *s = &app.shells[i];
            if (session_reap(s))
                app.dirty = true;
            fds[i + 1] = (struct pollfd){.fd = s->fd, .events = POLLIN};
            if (s->end > s->start)
                fds[i + 1].events |= POLLOUT;
            if (s->end - s->start > 1024 * 1024)
                fds[0].events = 0;
        }
        int timeout = 250;
        if (app.duration || app.dirty)
            timeout = (int)fmax(0, ceil(1000 * (last_frame + 1. / 35 - monotime())));
        if (input.len && !input.paste)
            timeout = (int)fmin(timeout, fmax(0, ceil(1000 * (input.deadline - monotime()))));
        int ready = poll(fds, FACES + 1, timeout);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            die("poll");
        }
        for (int i = 0; i < FACES; ++i) {
            Session *s = &app.shells[i];
            short ev = fds[i + 1].revents;
            if (ev & (POLLIN | POLLHUP | POLLERR)) {
                session_read(s);
                if (app.overview || app.duration || i == app.selected)
                    app.dirty = true;
            }
            if (ev & POLLOUT)
                session_flush(s);
        }
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            char data[8192];
            ssize_t n = read(STDIN_FILENO, data, sizeof data);
            if (n > 0)
                bytes(data, (size_t)n);
            else if (n == 0 || errno != EINTR)
                break;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        puts("termcompiz — four live shells on a terminal cube\n"
             "Usage: termcompiz\n\n"
             "Cube    Left/Right turn, Up/Down tilt, drag to orbit, 1–4 select\n"
             "        Enter opens the selected shell, Esc returns, Q quits\n"
             "Shell   Ctrl+G grabs the cube, Ctrl+Alt+Left/Right switches directly");
        return 0;
    }
    if (argc != 1) {
        fputs("Usage: termcompiz [--help]\n", stderr);
        return 2;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("termcompiz needs an interactive terminal.\n", stderr);
        return 1;
    }
    setlocale(LC_CTYPE, "");
    if (MB_CUR_MAX < 4)
        setlocale(LC_CTYPE, "C.UTF-8");
    app.shell = getenv("SHELL");
    if (!app.shell || !*app.shell) {
        struct passwd *pw = getpwuid(getuid());
        app.shell = pw && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
    }
    const char *base = strrchr(app.shell, '/');
    snprintf(app.shell_name, sizeof app.shell_name, "%s", base ? base + 1 : app.shell);
    for (char *p = app.shell_name; *p; ++p)
        if (!isgraph((unsigned char)*p))
            *p = '?';
    dimensions();
    if (tcgetattr(STDIN_FILENO, &app.cooked) < 0)
        die("reading terminal settings");
    for (int i = 0; i < FACES; ++i)
        app.shells[i].fd = -1;
    atexit(cleanup);
    struct sigaction act = {.sa_handler = on_signal};
    sigemptyset(&act.sa_mask);
    sigaction(SIGWINCH, &act, NULL);
    sigaction(SIGINT, &act, NULL);
    sigaction(SIGQUIT, &act, NULL);
    sigaction(SIGHUP, &act, NULL);
    sigaction(SIGTERM, &act, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
    for (int i = 0; i < FACES; ++i)
        session_open(&app, i);
    struct termios t = app.cooked;
    cfmakeraw(&t);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) < 0)
        die("entering raw mode");
    raw = true;
    fputs("\033[?1049h\033[?7l\033[?25l\033[?2004h\033[2J", stdout);
    app.overview = app.dirty = true;
    app.pose = app.to = (Pose){overview_yaw, .43, 1};
    run();
    return 0;
}
