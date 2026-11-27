// A perspective camera samples the cube at half-cell height. The two samples
// share a Unicode upper-half block, so even shallow roof edges stay legible.
#define _XOPEN_SOURCE 700
#include "termcompiz.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { DEFAULT = -1, INDEXED = 0x1000000 };
enum { BOLD = 1, ITALIC = 2, UNDERLINE = 4, REVERSE = 8, STRIKE = 16, BLINK = 32, CONCEAL = 64 };
typedef struct {
    uint32_t ch[VTERM_MAX_CHARS_PER_CELL];
    int fg, bg, flags, width;
} Cell;

static const int accents[FACES] = {0xffbc75, 0x79d8be, 0x95b9ff, 0xcf9fea};
static const int surfaces[FACES] = {0x48322e, 0x213f40, 0x293953, 0x3a2e49};
static const int ink = 0x12151e, bar = 0x202330, text_color = 0xe5e7ed, muted = 0xabb0c3;
static Cell *frame, *previous;
static int width, height;
static bool invalidate = true;

static Cell glyph(uint32_t ch, int fg, int bg, int flags)
{
    return (Cell){.ch = {ch}, .fg = fg, .bg = bg, .flags = flags, .width = 1};
}

static void put(int x, int y, Cell c)
{
    if (x >= 0 && x < width && y >= 0 && y < height)
        frame[(size_t)y * width + x] = c;
}

static void label(int x, int y, const char *str, int fg, int bg, int flags)
{
    while (*str && x < width) {
        wchar_t wc;
        int n = mbtowc(&wc, str, 4);
        if (n <= 0) {
            wc = '?';
            n = 1;
        }
        put(x++, y, glyph((uint32_t)wc, fg, bg, flags));
        str += n;
    }
}

static void strip(int y, int color)
{
    for (int x = 0; x < width; ++x)
        put(x, y, glyph(' ', muted, color, 0));
}

static int mix(int a, int b, double t)
{
    int r = (int)(((a >> 16) & 255) * (1 - t) + ((b >> 16) & 255) * t);
    int g = (int)(((a >> 8) & 255) * (1 - t) + ((b >> 8) & 255) * t);
    int bl = (int)((a & 255) * (1 - t) + (b & 255) * t);
    return (r << 16) | (g << 8) | bl;
}

static int color(VTermColor c)
{
    if (c.type & VTERM_COLOR_DEFAULT_MASK)
        return DEFAULT;
    if (VTERM_COLOR_IS_INDEXED(&c))
        return INDEXED + c.indexed.idx;
    return (c.rgb.red << 16) | (c.rgb.green << 8) | c.rgb.blue;
}

static Cell terminal_cell(const Session *s, int x, int y)
{
    VTermScreenCell src = {0};
    vterm_screen_get_cell(s->screen, (VTermPos){y, x}, &src);
    Cell c = glyph(' ', color(src.fg), color(src.bg), 0);
    if (src.chars[0] == UINT32_MAX) {
        c.width = 0;
        return c;
    }
    if (src.chars[0])
        memcpy(c.ch, src.chars, sizeof c.ch);
    c.width = src.width > 1 ? 2 : 1;
    c.flags = (src.attrs.bold ? BOLD : 0) | (src.attrs.italic ? ITALIC : 0) |
              (src.attrs.underline ? UNDERLINE : 0) | (src.attrs.reverse ? REVERSE : 0) |
              (src.attrs.strike ? STRIKE : 0) | (src.attrs.blink ? BLINK : 0);
#if VTERM_VERSION_MINOR >= 3 || VTERM_VERSION_MAJOR > 0
    if (src.attrs.conceal)
        c.flags |= CONCEAL;
#endif
    return c;
}

typedef struct {
    double x, y, z;
} Vec;
typedef struct {
    Vec out, right, up, eye;
    double fx, fy, cx, cy, pull;
} Camera;
typedef struct {
    int face;
    double u, v;
} Hit;

static Camera camera(Pose p)
{
    double sy = sin(p.yaw), cy = cos(p.yaw), sp = sin(p.pitch), cp = cos(p.pitch);
    const double distance = 5;
    double area = height > 1 ? height - 1 : 1;
    Camera c = {.out = {sy * cp, sp, cy * cp},
                .right = {cy, 0, -sy},
                .up = {-sy * sp, cp, -cy * sp},
                .eye = {distance * sy * cp, distance * sp, distance * cy * cp},
                .cx = width / 2.,
                .cy = area * (.5 - .038 * p.pullback),
                .pull = p.pullback};
    c.fx = (distance - 1) * (width / 2. * (1 - c.pull) + fmin(width * .34, area * 1.10) * c.pull);
    c.fy = (distance - 1) * area * (.5 - .182 * c.pull);
    return c;
}

static Vec ray(const Camera *c, double x, double y)
{
    double dx = (x - c->cx) / c->fx, dy = (c->cy - y) / c->fy;
    return (Vec){-c->out.x + dx * c->right.x + dy * c->up.x, -c->out.y + dy * c->up.y,
                 -c->out.z + dx * c->right.z + dy * c->up.z};
}

static Hit intersect(Vec eye, Vec d)
{
    // Only the three camera-facing planes can contribute a visible hit.
    if (fabs(eye.z) > 1 && d.z * eye.z < 0) {
        double sign = copysign(1., eye.z), t = (sign - eye.z) / d.z;
        double x = eye.x + t * d.x, y = eye.y + t * d.y;
        if (fabs(x) <= 1 && fabs(y) <= 1)
            return (Hit){sign > 0 ? 0 : 2, (1 + sign * x) / 2, (1 - y) / 2};
    }
    if (fabs(eye.x) > 1 && d.x * eye.x < 0) {
        double sign = copysign(1., eye.x), t = (sign - eye.x) / d.x;
        double z = eye.z + t * d.z, y = eye.y + t * d.y;
        if (fabs(z) <= 1 && fabs(y) <= 1)
            return (Hit){sign > 0 ? 1 : 3, (1 - sign * z) / 2, (1 - y) / 2};
    }
    if (fabs(eye.y) > 1 && d.y * eye.y < 0) {
        double sign = copysign(1., eye.y), t = (sign - eye.y) / d.y;
        double x = eye.x + t * d.x, z = eye.z + t * d.z;
        if (fabs(x) <= 1 && fabs(z) <= 1)
            return (Hit){sign > 0 ? 4 : 5, (1 + x) / 2, (1 + z) / 2};
    }
    return (Hit){.face = -1};
}

int face_under_cursor(const App *app, int x, int y)
{
    if (!width || !height)
        return -1;
    Camera c = camera(app->pose);
    int face = intersect(c.eye, ray(&c, x + .5, y + .5)).face;
    return face < FACES ? face : -1;
}

static Vec on_face(int face, double u, double v)
{
    double a = 2 * u - 1, y = 1 - 2 * v;
    switch (face) {
    case 0:
        return (Vec){a, y, 1};
    case 1:
        return (Vec){1, y, -a};
    case 2:
        return (Vec){-a, y, -1};
    default:
        return (Vec){-1, y, a};
    }
}

static void project(const Camera *c, Vec p, double *x, double *y)
{
    double depth = 5 - (p.x * c->out.x + p.y * c->out.y + p.z * c->out.z);
    *x = c->cx + c->fx * (p.x * c->right.x + p.z * c->right.z) / depth;
    *y = c->cy - c->fy * (p.x * c->up.x + p.y * c->up.y + p.z * c->up.z) / depth;
}

static bool face_number(Hit h)
{
    static const unsigned char digits[][5] = {
        {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1}};
    double x = (h.u - .59) / .045, y = (h.v - .51) / .069;
    if (x < 0 || x >= 7 || y < 0 || y >= 5)
        return false;
    int col = (int)x;
    if (col == 3)
        return false;
    int digit = col < 3 ? 0 : h.face + 1;
    return digits[digit][(int)y] & (4 >> (col % 4));
}

static double grid_dist(double t) { return fabs(t - nearbyint(t)); }

static int surface(const Camera *c, Hit h, Vec d, double y)
{
    if (h.face < 0) {
        int sky = mix(0x10131e, 0x252336, fmin(1., y / height));
        // Intersect the floor in world space so its vanishing points follow
        // the camera. Distant grid lines fade into the horizon.
        if (d.y < -.001 && c->eye.y > -1.55) {
            double t = (-1.55 - c->eye.y) / d.y;
            if (t < 20) {
                double gx = c->eye.x + t * d.x, gz = c->eye.z + t * d.z;
                double dist = fmin(grid_dist(gx), grid_dist(gz));
                double line = fmax(0., 1 - dist / fmin(.14, t / c->fx * 1.1));
                return mix(sky, 0x67627d, line * (1 - t / 20) * .55);
            }
        }
        return sky;
    }
    double edge = fmin(fmin(h.u, 1 - h.u), fmin(h.v, 1 - h.v));
    if (h.face >= FACES) {
        double radius = fmax(fabs(h.u - .5), fabs(h.v - .5));
        int cap = mix(0x373542, 0x64575a, (h.u + h.v) * .35);
        if (edge < .018)
            return 0xd4b39b;
        if (fabs(radius - .40) < .008 || fabs(radius - .135) < .016)
            return 0xb09889;
        if (radius < .06)
            return 0xe5bb91;
        return cap;
    }
    int base = surfaces[h.face], accent = accents[h.face];
    base = mix(base, ink, .10 + (h.u * .13 + h.v * .39));
    base = mix(ink, base, c->pull);
    if (edge < .010)
        return mix(base, accent, .84 * c->pull);
    if (h.v < .146 && c->pull > .28)
        return mix(base, accent, .23);
    if (face_number(h))
        return mix(base, accent, .41 * c->pull);
    return base;
}

typedef struct {
    double left, top, slope, shear, header_x, header_y;
    int first_row, first_col;
    VTermPos cursor;
    char name[48];
} Preview;

static Preview layout(const App *app, const Camera *c, int i)
{
    double inset = .042 * c->pull, top = .19 * c->pull;
    Preview p = {0};
    double right_x, right_y, bottom_x, bottom_y;
    project(c, on_face(i, inset, top), &p.left, &p.top);
    project(c, on_face(i, 1 - inset, top), &right_x, &right_y);
    project(c, on_face(i, inset, 1 - inset), &bottom_x, &bottom_y);
    p.slope = (right_y - p.top) / fmax(1., right_x - p.left);
    double span = bottom_y - p.top - p.slope * (bottom_x - p.left);
    p.shear = (bottom_x - p.left) / fmax(1., span);
    project(c, on_face(i, inset, .08), &p.header_x, &p.header_y);
    vterm_state_get_cursorpos(vterm_obtain_state(app->shells[i].vt), &p.cursor);
    p.first_row = (int)fmax(0, p.cursor.row - fmax(1., floor(span)) + 1);
    p.first_col = (int)fmax(0, p.cursor.col - fmax(1., floor(right_x - p.left)) + 1);
    snprintf(p.name, sizeof p.name, "%02d / %s", i + 1,
             app->shells[i].fd < 0 ? "exited" : app->shell_name);
    return p;
}

static void preview_cell(const App *app, const Camera *c, const Preview previews[], Hit h, int x,
                         int y, Cell *out)
{
    if (h.face < 0 || h.face >= FACES)
        return;
    double inset = .042 * c->pull, top = .19 * c->pull;
    if (h.u < inset || h.u >= 1 - inset || h.v >= 1 - inset)
        return;
    const Preview *p = &previews[h.face];
    if (h.v < top) {
        int col = x - (int)ceil(p->header_x - .5);
        if (col < 0 || col >= (int)strlen(p->name) || c->pull <= .5)
            return;
        // Snap the label to a baseline for each small group of letters.
        // This keeps the shell name readable on a receding side face.
        double baseline = p->header_y + p->slope * (col / 4 * 4 + 1);
        if (y == (int)floor(baseline))
            *out = glyph((unsigned char)p->name[col], accents[h.face], out->bg, BOLD);
        return;
    }
    // Snap each projected text row as a unit. Sampling glyph indices with
    // nearest-neighbour texture filtering would drop letters from commands.
    double row_top = p->top + (x + .5 - p->left) * p->slope;
    int visible_row = y - (int)ceil(row_top - .5);
    int row = visible_row + p->first_row;
    int col = x - (int)ceil(p->left + p->shear * (visible_row + .5) - .5) + p->first_col;
    if (col < 0 || col >= width || row < 0 || row >= height - 1)
        return;
    Cell cell = terminal_cell(&app->shells[h.face], col, row);
    if (h.face == app->selected && app->shells[h.face].cursor && app->shells[h.face].fd >= 0 &&
        col == p->cursor.col && row == p->cursor.row && cell.ch[0] == ' ') {
        *out = glyph(0x258e, accents[h.face], out->bg, 0);
        return;
    }
    if (cell.ch[0] == ' ' && cell.bg == DEFAULT && !cell.flags)
        return;
    if (cell.width != 1)
        cell = glyph(0x25aa, cell.fg, cell.bg, 0);
    if (cell.fg == DEFAULT)
        cell.fg = text_color;
    if (cell.bg == DEFAULT)
        cell.bg = out->bg;
    *out = cell;
}

static int average4(const int colors[4])
{
    int rb = 0, g = 0;
    for (int i = 0; i < 4; ++i) {
        rb += colors[i] & 0xff00ff;
        g += colors[i] & 0x00ff00;
    }
    return ((rb >> 2) & 0xff00ff) | ((g >> 2) & 0x00ff00);
}

static int half_cell(const Camera *c, int x, int y, int half, Hit *middle)
{
    int colors[4];
    for (int n = 0; n < 4; ++n) {
        double py = y + half * .5 + (n / 2) * .25 + .125;
        Vec d = ray(c, x + (n % 2) * .5 + .25, py);
        Hit hit = intersect(c->eye, d);
        colors[n] = surface(c, hit, d, py);
    }
    Vec center = ray(c, x + .5, y + half * .5 + .25);
    *middle = intersect(c->eye, center);
    return average4(colors);
}

static void scene(const App *app)
{
    Camera c = camera(app->pose);
    Preview previews[FACES];
    for (int i = 0; i < FACES; ++i)
        previews[i] = layout(app, &c, i);
    for (int y = 0; y < height - 1; ++y) {
        for (int x = 0; x < width; ++x) {
            Hit a, b;
            int upper = half_cell(&c, x, y, 0, &a), lower = half_cell(&c, x, y, 1, &b);
            // Merge subpixel differences too small to see. Large areas of
            // shell and sky can then travel as runs of identical spaces.
            if (abs((upper >> 16) - (lower >> 16)) < 4 &&
                abs(((upper >> 8) & 255) - ((lower >> 8) & 255)) < 4 &&
                abs((upper & 255) - (lower & 255)) < 4)
                upper = lower;
            upper &= 0xfcfcfc;
            lower &= 0xfcfcfc;
            Cell pixel =
                upper == lower ? glyph(' ', DEFAULT, lower, 0) : glyph(0x2580, upper, lower, 0);
            if (a.face == b.face) {
                Hit mid = {a.face, (a.u + b.u) * .5, (a.v + b.v) * .5};
                preview_cell(app, &c, previews, mid, x, y, &pixel);
                unsigned hash = (unsigned)x * 314159u ^ (unsigned)y * 2654435761u;
                hash ^= hash >> 16;
                if (a.face < 0 && y < height / 3 && hash % 97 == 0)
                    pixel = glyph(0xb7, 0x827f94, lower, 0);
            }
            put(x, y, pixel);
        }
    }
}

static void chrome(const App *app)
{
    int face = app->selected, bottom = height - 1, accent = accents[face];
    strip(bottom, bar);
    if (app->overview) {
        if (height > 3) {
            strip(0, ink);
            label(1, 0, "◇  TERMCOMPIZ", text_color, ink, BOLD);
            if (width >= 35)
                label(16, 0, "/  Cube view", muted, ink, 0);
            int live = 0;
            for (int i = 0; i < FACES; ++i)
                live += app->shells[i].fd >= 0;
            char count[24];
            snprintf(count, sizeof count, "●  %d live", live);
            if (width >= 47)
                label(width - 10, 0, count, accent, ink, 0);
        }
        for (int i = 0; i < FACES; ++i) {
            char n[24];
            snprintf(n, sizeof n, " %02d ", i + 1);
            label(i * 4, bottom, n, i == face ? ink : muted, i == face ? accent : bar,
                  i == face ? BOLD : 0);
        }
        bool closed = app->shells[face].fd < 0;
        const char *keys = closed ? "↵ Restart" : "↵ Open";
        if (width >= 33)
            keys = closed ? "↵ Restart Q Quit" : "↵ Open  Q Quit";
        if (width >= 52)
            keys = closed ? "← → Turn   Enter Restart   Q Quit" : "← → Turn   Enter Open   Q Quit";
        if (width >= 73 && !closed)
            keys = "← → Turn   ↑ ↓ Tilt   Drag Orbit   Enter Open   Q Quit";
        int len = (int)mbstowcs(NULL, keys, 0);
        label((int)fmax(17, width - len - 1), bottom, keys, text_color, bar, 0);
    } else {
        char n[24];
        snprintf(n, sizeof n, " %02d / 04 ", face + 1);
        label(0, bottom, n, ink, accent, BOLD);
        if (width > 35)
            label(11, bottom, app->shell_name, text_color, bar, 0);
        const char *keys = width >= 67   ? "Ctrl+Alt+←/→ Turn   Ctrl+G Cube"
                           : width >= 22 ? "Ctrl+G Cube"
                                         : "^G Cube";
        int len = (int)mbstowcs(NULL, keys, 0);
        label((int)fmax(9, width - len - 1), bottom, keys, text_color, bar, 0);
    }
}

static void emit_color(int c, bool bg)
{
    if (c == DEFAULT)
        printf("%d", bg ? 49 : 39);
    else if (c >= INDEXED)
        printf("%d;5;%d", bg ? 48 : 38, c - INDEXED);
    else
        printf("%d;2;%d;%d;%d", bg ? 48 : 38, c >> 16, (c >> 8) & 255, c & 255);
}

static void style(Cell *pen, Cell c)
{
    // A space with no attributes only paints its background.
    if (c.ch[0] == ' ' && !c.flags && pen->fg != -2)
        c.fg = pen->fg;
    if (pen->flags == c.flags && pen->fg != -2) {
        bool fg = pen->fg != c.fg, bg = pen->bg != c.bg;
        if (!fg && !bg)
            return;
        fputs("\033[", stdout);
        if (fg)
            emit_color(c.fg, false);
        if (fg && bg)
            putchar(';');
        if (bg)
            emit_color(c.bg, true);
        putchar('m');
        *pen = c;
        return;
    }
    fputs("\033[0", stdout);
    if (c.flags & BOLD)
        fputs(";1", stdout);
    if (c.flags & ITALIC)
        fputs(";3", stdout);
    if (c.flags & UNDERLINE)
        fputs(";4", stdout);
    if (c.flags & BLINK)
        fputs(";5", stdout);
    if (c.flags & REVERSE)
        fputs(";7", stdout);
    if (c.flags & CONCEAL)
        fputs(";8", stdout);
    if (c.flags & STRIKE)
        fputs(";9", stdout);
    if (c.fg != DEFAULT) {
        putchar(';');
        emit_color(c.fg, false);
    }
    if (c.bg != DEFAULT) {
        putchar(';');
        emit_color(c.bg, true);
    }
    putchar('m');
    *pen = c;
}

static void utf8(uint32_t ch)
{
    if (ch < 128) {
        putchar((int)ch);
        return;
    }
    if (ch < 0x800)
        putchar(0xc0 | (ch >> 6));
    else {
        if (ch < 0x10000)
            putchar(0xe0 | (ch >> 12));
        else {
            putchar(0xf0 | (ch >> 18));
            putchar(0x80 | ((ch >> 12) & 63));
        }
        putchar(0x80 | ((ch >> 6) & 63));
    }
    putchar(0x80 | (ch & 63));
}

void renderer_reset(void) { invalidate = true; }
void renderer_free(void)
{
    free(frame);
    free(previous);
}

void render(App *app)
{
    if (width != app->cols || height != app->rows) {
        width = app->cols;
        height = app->rows;
        size_t size = (size_t)width * height * sizeof(Cell);
        free(frame);
        free(previous);
        frame = malloc(size);
        previous = malloc(size);
        if (!frame || !previous)
            die("screen buffer");
        invalidate = true;
    }
    bool flat = !app->overview && app->duration == 0;
    Session *s = &app->shells[app->selected];
    if (flat) {
        for (int y = 0; y < height - 1; ++y)
            for (int x = 0; x < width; ++x)
                put(x, y, terminal_cell(s, x, y));
    } else
        scene(app);
    chrome(app);

    fputs("\033[?25l", stdout);
    Cell pen = {.fg = -2};
    for (int y = 0; y < height; ++y) {
        Cell *row = frame + (size_t)y * width, *old = previous + (size_t)y * width;
        int first = 0, last = width - 1;
        if (!invalidate) {
            while (first <= last && !memcmp(row + first, old + first, sizeof(Cell)))
                ++first;
            while (last >= first && !memcmp(row + last, old + last, sizeof(Cell)))
                --last;
        }
        if (first > last)
            continue;
        if (first && row[first].width == 0)
            --first;
        printf("\033[%d;%dH", y + 1, first + 1);
        for (int x = first; x <= last; ++x) {
            Cell c = row[x];
            if (!c.width)
                continue;
            style(&pen, c);
            for (int j = 0; j < VTERM_MAX_CHARS_PER_CELL && c.ch[j]; ++j)
                utf8(c.ch[j]);
        }
    }
    if (flat && s->cursor && height > 1) {
        VTermPos pos;
        vterm_state_get_cursorpos(vterm_obtain_state(s->vt), &pos);
        if (pos.col < width && pos.row < height - 1)
            printf("\033[%d;%dH\033[?25h", pos.row + 1, pos.col + 1);
    }
    Cell *temp = frame;
    frame = previous;
    previous = temp;
    invalidate = false;
    fflush(stdout);
}
