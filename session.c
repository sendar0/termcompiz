#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#include "termcompiz.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

static void disconnect(Session *s)
{
    if (s->fd >= 0)
        close(s->fd);
    s->fd = -1;
    s->start = s->end = 0;
}

void session_send(Session *s, const char *bytes, size_t count)
{
    if (s->fd < 0 || !count)
        return;
    if (s->start && s->end + count > s->capacity) {
        memmove(s->pending, s->pending + s->start, s->end - s->start);
        s->end -= s->start;
        s->start = 0;
    }
    if (s->end + count > s->capacity) {
        size_t capacity = (s->end + count) * 2;
        char *p = realloc(s->pending, capacity);
        if (!p)
            die("input buffer");
        s->pending = p;
        s->capacity = capacity;
    }
    memcpy(s->pending + s->end, bytes, count);
    s->end += count;
}

void session_flush(Session *s)
{
    if (s->start == s->end || s->fd < 0)
        return;
    ssize_t n = write(s->fd, s->pending + s->start, s->end - s->start);
    if (n > 0) {
        s->start += (size_t)n;
        if (s->start == s->end)
            s->start = s->end = 0;
    } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
        disconnect(s);
    }
}

static void terminal_reply(const char *bytes, size_t count, void *user)
{
    session_send(user, bytes, count);
}

static int property(VTermProp prop, VTermValue *val, void *user)
{
    Session *s = user;
    if (prop == VTERM_PROP_CURSORVISIBLE)
        s->cursor = val->boolean;
    if (prop == VTERM_PROP_MOUSE)
        s->mouse = val->number;
    return 1;
}

static const VTermScreenCallbacks callbacks = {.settermprop = property};

static struct winsize dimensions(const App *app)
{
    // Keep a usable prompt width even when the host collapses to a few cells.
    // Some interactive shells abort while reflowing history in a tiny PTY.
    return (struct winsize){.ws_row = app->rows > 4 ? app->rows - 1 : 4,
                            .ws_col = app->cols >= 16 ? app->cols : 16};
}

void session_open(App *app, int index)
{
    Session *s = &app->shells[index];
    // A PTY can hang up just before its child is ready to be reaped.
    if (s->pid > 0)
        return;
    if (s->vt)
        vterm_free(s->vt);
    struct winsize size = dimensions(app);
    s->vt = vterm_new(size.ws_row, size.ws_col);
    if (!s->vt)
        die("creating terminal");
    vterm_set_utf8(s->vt, 1);
    s->screen = vterm_obtain_screen(s->vt);
    s->cursor = true;
    s->mouse = VTERM_PROP_MOUSE_NONE;
    vterm_screen_set_callbacks(s->screen, &callbacks, s);
    vterm_screen_enable_altscreen(s->screen, 1);
    vterm_screen_reset(s->screen, 1);
    vterm_output_set_callback(s->vt, terminal_reply, s);

    int master;
    pid_t pid = forkpty(&master, NULL, &app->cooked, &size);
    if (pid < 0)
        die("forkpty");
    if (pid == 0) {
        const int signals[] = {SIGINT,  SIGQUIT, SIGTERM, SIGHUP,   SIGPIPE,
                               SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH, SIGCHLD};
        for (size_t i = 0; i < sizeof signals / sizeof signals[0]; ++i)
            signal(signals[i], SIG_DFL);
        char face[] = {(char)('1' + index), 0};
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        setenv("TERMCOMPIZ_FACE", face, 1);
        execlp(app->shell, app->shell, "-i", (char *)NULL);
        perror(app->shell);
        _exit(127);
    }
    s->pid = pid;
    s->fd = master;
    if (fcntl(master, F_SETFD, FD_CLOEXEC) < 0 || fcntl(master, F_SETFL, O_NONBLOCK) < 0)
        die("configuring PTY");
}

void session_resize(App *app, Session *s)
{
    struct winsize size = dimensions(app);
    vterm_set_size(s->vt, size.ws_row, size.ws_col);
    if (s->fd >= 0)
        ioctl(s->fd, TIOCSWINSZ, &size);
}

void session_read(Session *s)
{
    // A busy hidden face must leave time for input and animation.
    char buf[16384];
    for (int i = 0; i < 4; ++i) {
        ssize_t n = read(s->fd, buf, sizeof buf);
        if (n > 0)
            vterm_input_write(s->vt, buf, (size_t)n);
        else {
            if (n == 0 || (errno != EAGAIN && errno != EINTR))
                disconnect(s);
            break;
        }
    }
    vterm_screen_flush_damage(s->screen);
}

bool session_reap(Session *s)
{
    if (s->pid <= 0 || waitpid(s->pid, NULL, WNOHANG) != s->pid)
        return false;
    s->pid = 0;
    if (s->fd >= 0) {
        // A background process can retain the slave after its shell exits.
        session_read(s);
        disconnect(s);
    }
    return true;
}

void sessions_close(App *app)
{
    for (int i = 0; i < FACES; ++i) {
        Session *s = &app->shells[i];
        disconnect(s);
        if (s->pid > 0)
            kill(s->pid, SIGHUP);
    }
    double deadline = monotime() + 0.35;
    for (int i = 0; i < FACES; ++i) {
        Session *s = &app->shells[i];
        while (s->pid > 0) {
            pid_t done = waitpid(s->pid, NULL, WNOHANG);
            if (done > 0 || (done < 0 && errno == ECHILD))
                break;
            if (monotime() >= deadline) {
                kill(s->pid, SIGKILL);
                while (waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            nanosleep(&(struct timespec){.tv_nsec = 5000000}, NULL);
        }
        if (s->vt)
            vterm_free(s->vt);
        free(s->pending);
    }
}
