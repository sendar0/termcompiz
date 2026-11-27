#ifndef TERMCOMPIZ_H
#define TERMCOMPIZ_H

#include <stdbool.h>
#include <sys/types.h>
#include <termios.h>
#include <vterm.h>

#define FACES 4
#define QUARTER 1.5707963267948966

typedef struct {
    int fd;
    pid_t pid;
    VTerm *vt;
    VTermScreen *screen;
    bool cursor;
    int mouse;
    char *pending;
    size_t start, end, capacity;
} Session;

typedef struct {
    double yaw, pitch, pullback;
} Pose;

typedef struct {
    Session shells[FACES];
    const char *shell;
    char shell_name[32];
    struct termios cooked;
    int rows, cols, selected, origin;
    bool overview, dirty, dragging;
    int drag_x, drag_y;
    Pose pose, from, to, drag_pose;
    double started, duration, lift;
} App;

double monotime(void);
_Noreturn void die(const char *message);
void session_open(App *app, int index);
void session_resize(App *app, Session *s);
void session_send(Session *s, const char *bytes, size_t count);
void session_flush(Session *s);
void session_read(Session *s);
bool session_reap(Session *s);
void sessions_close(App *app);
void render(App *app);
int face_under_cursor(const App *app, int x, int y);
void renderer_reset(void);
void renderer_free(void);

#endif
