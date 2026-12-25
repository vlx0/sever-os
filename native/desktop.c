#include "platform.h"
#include "process.h"
#include "install.h"

struct sprite { int w, h; const uint16_t *data; };
#include "desktop_art.h"

enum { TASK_SIZE = 48, ROWS = 8, MAX_FILES = 32 };
enum { BOOT_FILES, HOME_FILES, IMPORT_FILES, INSTALLED_FILES };
enum { TILE_W = 512, TILE_H = 16, POINTER_W = 12, POINTER_H = 17 };
enum { MAX_WINDOWS = 4, WINDOW_NOTE = 1, WINDOW_TEXT = 2, TEXT_ROWS = 12, TEXT_COLS = 48 };
struct rect { int x, y, right, bottom; };
struct window {
    int open, pid, kind, x, y, w, h, z;
    char title[32];
    struct note_state note;
    char lines[TEXT_ROWS][TEXT_COLS + 1];
    int rows, cols;
};
struct layer { int explorer, index, z; };
static struct window windows[MAX_WINDOWS];
static int next_z = 1;
static int focused_window = -1;
static int files_z;
static int refresh_home;
static int return_to_terminal;
static struct rect clip;
static uint32_t tile[TILE_H][TILE_W];
static unsigned directory_version;
static const struct screen *fb;
static int width, height, mx, my, left_down;
static int files_open, menu_open, location, selected, first, menu_selection;
static int last_hit;
static uint64_t last_click;
static char names[MAX_FILES][96], open_command[104];
static unsigned count;
static const char *folder_error;
static uint32_t under_cursor[POINTER_H][POINTER_W];
static int cursor_drawn;
static const char *const shape[POINTER_H] = {
    "X","XX","X.X","X..X","X...X","X....X","X.....X","X......X",
    "X.......X","X........X","X.....XXXXX","X..X..X","X.X X..X",
    "XX  X..X","X    X..X","     X..X","      XX"
};

static struct rect area(int x, int y, int w, int h) {
    return (struct rect){x, y, x + w, y + h};
}

static int smaller(int a, int b) { return a < b ? a : b; }
static int larger(int a, int b) { return a > b ? a : b; }

static struct rect intersection(struct rect a, struct rect b) {
    return (struct rect){larger(a.x, b.x), larger(a.y, b.y),
                         smaller(a.right, b.right), smaller(a.bottom, b.bottom)};
}

static uint32_t native_color(uint32_t rgb) {
    if (fb->format) return rgb;
    return ((rgb & 255) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 255);
}

static volatile uint32_t *row(int y) {
    return (volatile uint32_t *)(uintptr_t)fb->address + (size_t)y * fb->stride;
}

static uint32_t from565(uint16_t v) {
    unsigned r = v >> 11, g = (v >> 5) & 63, b = v & 31;
    return native_color(((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2));
}

/* All callers use rectangles inside the verified desktop or terminal bounds. */
static void frame_fill(int x, int y, int w, int h, uint32_t rgb) {
    uint32_t color = native_color(rgb);
    for (int j = 0; j < h; ++j) {
        volatile uint32_t *out = row(y+j) + x;
        for (int i = 0; i < w; ++i) out[i] = color;
    }
}

static void fill(int x, int y, int w, int h, uint32_t rgb) {
    struct rect r = intersection(clip, area(x,y,w,h));
    uint32_t color = native_color(rgb);
    for (int j = r.y; j < r.bottom; ++j)
        for (int i = r.x; i < r.right; ++i) tile[j-clip.y][i-clip.x] = color;
}

static void blit(const struct sprite *s, int x, int y) {
    struct rect r = intersection(clip, area(x,y,s->w,s->h));
    for (int j = r.y; j < r.bottom; ++j) {
        for (int i = r.x; i < r.right; ++i) {
            uint16_t color = s->data[(j-y)*s->w+i-x];
            if (color != 0xf81f) tile[j-clip.y][i-clip.x] = from565(color);
        }
    }
}

static void text_run(const char *s, int x, int y, int selected_row, int limit) {
    /* The font atlas contains dark ink on white. Keep the selection background. */
    if (y >= clip.bottom || y+ascii.h <= clip.y) return;
    for (int n = 0; *s && n < limit && x < clip.right; ++s, ++n, x += 10) {
        unsigned c = (unsigned char)*s;
        if (c < 32 || c > 126) continue;
        struct rect r = intersection(clip, area(x,y,13,ascii.h));
        for (int j = r.y; j < r.bottom; ++j) {
            const uint16_t *glyph = ascii.data + (j-y)*ascii.w + (c-32)*14;
            for (int i = r.x; i < r.right; ++i) {
                uint16_t color = glyph[i-x];
                if (color != 0xffff) {
                    if (selected_row) color &= 0xe7ff;
                    tile[j-clip.y][i-clip.x] = from565(color);
                }
            }
        }
    }
}

void terminal_pointer(int show) {
    if (!fb || show == cursor_drawn) return;
    for (int j = 0; j < POINTER_H && my+j < height; ++j) {
        volatile uint32_t *out = row(my+j)+mx;
        for (int i = 0; shape[j][i] && mx+i < width; ++i) {
            if (shape[j][i] == ' ') continue;
            if (show) {
                under_cursor[j][i] = out[i];
                out[i] = shape[j][i] == 'X' ? native_color(0x18202a) : 0xffffff;
            } else out[i] = under_cursor[j][i];
        }
    }
    cursor_drawn = show;
}

static int clamp(int value, int max) {
    return value < 0 ? 0 : value > max ? max : value;
}

static int move(const struct input_event *e) {
    if (e->absolute) {
        mx = clamp(e->x, width-1);
        my = clamp(e->y, height-1);
    } else {
        mx = clamp(mx + e->dx, width-1);
        my = clamp(my + e->dy, height-1);
    }
    int pressed = (e->buttons & 1) && !left_down;
    left_down = e->buttons & 1;
    return pressed;
}

static int hit(int px, int py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x+w && py < y+h;
}

static int inside(int x, int y, int w, int h) {
    return hit(mx, my, x, y, w, h);
}

static int bar_x(void) { return (width-task_icons.w)/2; }
static int menu_x(void) { return (width-menu.w)/2; }
static int menu_y(void) { return height-TASK_SIZE-10-menu.h; }
static int files_x(void) { return (width-explorer.w)/2; }
static int files_y(void) { return (height-TASK_SIZE-explorer.h)/2; }

static void paint_note(struct note_state *n, int x, int y) {
    fill(x,y,536,342,0xbac9d8);
    fill(x+1,y+1,534,340,0xffffff);
    blit(&note_header,x,y);
    text_run(n->name,x+24,y+48,0,31);
    fill(x+16,y+75,504,1,0xe2e8ef);
    for (int i = 0; i < NOTE_ROWS; ++i)
        text_run(n->rows[i].text,x+24,y+86+i*20,0,NOTE_COLUMNS);
    fill(x+23+n->caret_col*10,y+88+n->caret_row*20,1,16,0x1471ba);
    fill(x+1,y+300,534,41,0xf4f7fb);
    struct sprite status = {note_status.w,18,note_status.data+n->status*18*note_status.w};
    blit(&status,x+13,y+311);
    if (n->status == NOTE_CONFIRM) blit(&discard_note,x+396,y+308);
}

static void paint_text_window(struct window *win) {
    int x = win->x, y = win->y, w = win->w, h = win->h;
    fill(x, y, w, h, 0xbac9d8);
    fill(x+1, y+1, w-2, h-2, 0xffffff);
    fill(x+1, y+1, w-2, 36, 0xf4f7fb);
    fill(x+1, y+37, w-2, 1, 0xe2e8ef);
    text_run(win->title, x+12, y+11, 0, 24);
    text_run("X", x+w-26, y+11, 0, 1);
    for (int row = 0; row < win->rows; ++row)
        text_run(win->lines[row], x+12, y+48 + row*20, 0, win->cols);
}

static void paint_explorer(void) {
    int x = files_x(), y = files_y();
    blit(&explorer, x, y);
    fill(x+8, y+108+46*location, 3, 22, 0x1678bd);
    for (int i = 0; i < ROWS && (unsigned)(first+i) < count; ++i) {
        int top = y+102+i*27, active = first+i == selected;
        if (active) fill(x+172, top, 349, 25, 0xe5f1fc);
        text_run(names[first+i], x+182, top+2, active, 33);
    }
    if (!count && !folder_error) blit(&empty_folder, x+182, y+111);
    if (folder_error) text_run(folder_error, x+175, y+318, 0, 33);
    if (location == HOME_FILES) blit(&new_note,x+381,y+62);
    if (location == IMPORT_FILES) blit(&install_buttons,x+173,y+62);
    if (count > ROWS) {
        int track = ROWS*27;
        fill(x+526, y+102+first*track/(int)count, 3, ROWS*track/(int)count, 0x8295a6);
    }
}

static uint32_t clock_pixels[14][60];
static int update_clock(void) {
    static unsigned displayed = UINT32_MAX;
    if (boot_clock_seconds == UINT32_MAX) return 0;
    unsigned minute = (unsigned)((boot_clock_seconds + uptime_seconds()) / 60 % 1440);
    if (minute == displayed) return 0;
    displayed = minute;
    char clock[] = "00:00";
    clock[0] += minute/60/10; clock[1] += minute/60%10;
    clock[3] += minute%60/10; clock[4] += minute%60%10;
    uint32_t bg = native_color(0xe7eff8);
    for (unsigned y = 0; y < 14; ++y)
        for (unsigned x = 0; x < 60; ++x) clock_pixels[y][x] = bg;
    struct screen face = {(uintptr_t)clock_pixels, sizeof(clock_pixels), 60, 14, 60, fb->format};
    draw_text(&face, clock, 0, 0, 2, native_color(0x26384b));
    return 1;
}

static void compose(void) {
    for (int y = clip.y; y < clip.bottom && y < height-TASK_SIZE; ++y) {
        const uint16_t *src = wall.data + ((uint64_t)y*wall.h/height)*wall.w;
        uint64_t start = (uint64_t)clip.x * wall.w;
        unsigned pos = (unsigned)(start/width), remainder = (unsigned)(start%width);
        for (int x = clip.x; x < clip.right; ++x) {
            tile[y-clip.y][x-clip.x] = from565(src[pos]);
            remainder += wall.w;
            if (remainder >= (unsigned)width) { remainder -= width; ++pos; }
        }
    }
    blit(&shortcut_files, 12, 20);
    blit(&shortcut_terminal, 12, 104);
    fill(0, height-TASK_SIZE, width, TASK_SIZE, 0xe7eff8);
    blit(&task_icons, bar_x(), height-TASK_SIZE);
    fill(0, height-TASK_SIZE, width, 1, 0xffffff);
    if (boot_clock_seconds != UINT32_MAX) {
        int x = width-78, y = height-30;
        struct rect r = intersection(clip, area(x,y,60,14));
        for (int j = r.y; j < r.bottom; ++j)
            for (int i = r.x; i < r.right; ++i) tile[j-clip.y][i-clip.x] = clock_pixels[j-y][i-x];
    }
    int slot = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (!windows[i].open) continue;
        int bx = bar_x() + 144 + 4 + slot * 92;
        if (bx + 88 > width) break;
        int by = height - 44;
        fill(bx, by, 88, 40, i == focused_window ? 0xd3e4f5 : 0xeef4fa);
        fill(bx, by, 88, 1, 0xffffff);
        text_run(windows[i].title, bx+6, by+12, 0, 8);
        if (i == focused_window) fill(bx+32, height-4, 24, 3, 0x1471ba);
        ++slot;
    }
    if (files_open) fill(bar_x()+67, height-4, 11, 3, 0x1471ba);
    if (menu_open) fill(bar_x()+19, height-4, 11, 3, 0x1471ba);
    struct layer layers[MAX_WINDOWS + 1];
    int n = 0;
    if (files_open) layers[n++] = (struct layer){1, 0, files_z};
    for (int i = 0; i < MAX_WINDOWS; ++i)
        if (windows[i].open) layers[n++] = (struct layer){0, i, windows[i].z};
    for (int i = 0; i < n; ++i)
        for (int j = i+1; j < n; ++j)
            if (layers[j].z < layers[i].z) { struct layer t = layers[i]; layers[i] = layers[j]; layers[j] = t; }
    for (int k = 0; k < n; ++k) {
        if (layers[k].explorer) paint_explorer();
        else {
            struct window *win = &windows[layers[k].index];
            if (win->kind == WINDOW_NOTE) paint_note(&win->note, win->x, win->y);
            else paint_text_window(win);
        }
    }
    if (menu_open) {
        blit(&menu, menu_x(), menu_y());
        if (menu_selection == 2) fill(menu_x()+119, menu_y()+190,124,2,0x1978ba);
        else fill(menu_x()+68+152*menu_selection, menu_y()+166, 54, 2, 0x1978ba);
    }
    struct rect pointer = intersection(clip, area(mx,my,POINTER_W,POINTER_H));
    for (int y = pointer.y; y < pointer.bottom; ++y) {
        const char *mask = shape[y-my];
        for (int dx = 0; mask[dx] && mx+dx < pointer.right; ++dx) {
            if (mx+dx < pointer.x || mask[dx] == ' ') continue;
            tile[y-clip.y][mx+dx-clip.x] = mask[dx] == 'X' ? native_color(0x18202a) : 0xffffff;
        }
    }
}

/* Build each damaged tile in ordinary RAM, including its cursor. A scanline
   reaches video memory once, after all the overlapping layers are complete. */
static void present(struct rect damage) {
    damage = intersection(damage, area(0,0,width,height));
    for (int y = damage.y; y < damage.bottom; y += TILE_H) {
        for (int x = damage.x; x < damage.right; x += TILE_W) {
            clip = intersection(damage, area(x,y,TILE_W,TILE_H));
            compose();
            for (int j = y; j < clip.bottom; ++j) {
                volatile uint32_t *dst = row(j)+x;
                const uint32_t *src = tile[j-y];
                size_t n = (unsigned)(clip.right-x);
                __asm__ volatile("rep movsl" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
            }
        }
    }
}

struct view_state {
    int files, menu, selected, first, pin, focus;
    unsigned directory;
};

static struct view_state state(void) {
    return (struct view_state){files_open,menu_open,selected,first,menu_selection,focused_window,directory_version};
}

static void update_view(struct view_state old) {
    int x = files_x(), y = files_y();
    if (old.files != files_open || (files_open && (old.directory != directory_version || old.first != first))) {
        present(area(x,y,explorer.w,explorer.h));
    } else if (files_open && old.selected != selected) {
        present(area(x+172,y+102+27*(old.selected-first),349,25));
        present(area(x+172,y+102+27*(selected-first),349,25));
    }
    if (old.menu != menu_open) present(area(menu_x(),menu_y(),menu.w,menu.h));
    else if (menu_open && old.pin != menu_selection) present(area(menu_x()+68,menu_y()+166,206,27));
    if (old.files != files_open) present(area(bar_x()+67,height-4,11,3));
    if (old.menu != menu_open) present(area(bar_x()+19,height-4,11,3));
    if (old.focus != focused_window) present(area(bar_x()+144, height-44, width-(bar_x()+144), 44));
}

static void update_pointer(int old_x, int old_y) {
    if (old_x == mx && old_y == my) return;
    struct rect old = area(old_x,old_y,POINTER_W,POINTER_H);
    struct rect next = area(mx,my,POINTER_W,POINTER_H);
    struct rect overlap = intersection(old, next);
    if (overlap.x < overlap.right && overlap.y < overlap.bottom) {
        present((struct rect){smaller(old_x, mx), smaller(old_y, my),
                              larger(old.right, next.right), larger(old.bottom, next.bottom)});
    } else {
        present(old);
        present(next);
    }
}

static struct window *window_for(struct process *p) {
    if (!p || p->window <= 0 || p->window > MAX_WINDOWS) return NULL;
    struct window *win = &windows[p->window - 1];
    return win->open && win->pid == p->pid ? win : NULL;
}

static struct window *alloc_window(struct process *p, int kind, const char *title, int w, int h) {
    int index = -1;
    for (int i = 0; i < MAX_WINDOWS; ++i) if (!windows[i].open) { index = i; break; }
    if (index < 0) return NULL;
    int open_count = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) if (windows[i].open) ++open_count;
    struct window *win = &windows[index];
    for (unsigned k = 0; k < sizeof(*win); ++k) ((uint8_t *)win)[k] = 0;
    win->open = 1; win->pid = p->pid; win->kind = kind; win->w = w; win->h = h;
    win->z = ++next_z;
    unsigned n = 0;
    while (title[n] && n < sizeof(win->title)-1) { win->title[n] = title[n]; ++n; }
    win->title[n] = 0;
    int x = files_x() + open_count * 56;
    int y = files_y() + open_count * 36;
    if (x + w > width) x = width - w;
    if (y + h > height - TASK_SIZE) y = height - TASK_SIZE - h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    win->x = x; win->y = y;
    p->window = index + 1;
    focused_window = index;
    return win;
}

static void focus_window(int index) {
    if (index < 0 || index >= MAX_WINDOWS || !windows[index].open) return;
    if (focused_window == index) return;
    focused_window = index;
    windows[index].z = ++next_z;
    serial_text("SEVER DESKTOP: FOCUS "); serial_text(windows[index].title); serial_text("\r\n");
    present(area(0, 0, width, height));
}

static void switch_window(void) {
    int order[MAX_WINDOWS], n = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) if (windows[i].open) order[n++] = i;
    if (!n) return;
    int pos = -1;
    for (int i = 0; i < n; ++i) if (order[i] == focused_window) pos = i;
    int next = order[(pos + 1) % n];
    if (next == focused_window) return;
    focus_window(next);
}

void window_close(struct process *p) {
    struct window *win = window_for(p);
    if (!win) return;
    int index = (int)(win - windows);
    if (win->kind == WINDOW_NOTE && win->note.open) {
        win->note.open = 0;
        serial_text("SEVER EDITOR: CLOSE\r\n");
        refresh_home = 1;
    } else if (win->kind == WINDOW_TEXT) {
        serial_text("SEVER WINDOW: CLOSE "); serial_text(win->title); serial_text("\r\n");
    }
    win->open = 0;
    p->window = 0;
    if (focused_window == index) {
        focused_window = -1;
        int best = -1;
        for (int i = 0; i < MAX_WINDOWS; ++i)
            if (windows[i].open && (best < 0 || windows[i].z > windows[best].z)) best = i;
        if (best >= 0) {
            focused_window = best;
            serial_text("SEVER DESKTOP: FOCUS "); serial_text(windows[best].title); serial_text("\r\n");
        }
    }
    present(area(0, 0, width, height));
}

int desktop_take_refresh(void) {
    int value = refresh_home;
    refresh_home = 0;
    return value;
}

void desktop_return_to_terminal(void) {
    return_to_terminal = 1;
}

static int any_window_open(void) {
    for (int i = 0; i < MAX_WINDOWS; ++i) if (windows[i].open) return 1;
    return 0;
}

int open_text_window(const char *title, unsigned w, unsigned h) {
    struct process *p = current_process();
    if (!p || !fb) return 0;
    if (window_for(p)) return 0;
    struct window *win = alloc_window(p, WINDOW_TEXT, title, (int)w, (int)h);
    if (!win) return 0;
    win->cols = (win->w - 24) / 10;
    if (win->cols > TEXT_COLS) win->cols = TEXT_COLS;
    win->rows = (win->h - 48) / 20;
    if (win->rows > TEXT_ROWS) win->rows = TEXT_ROWS;
    update_clock();
    present(area(0, 0, width, height));
    serial_text("SEVER WINDOW: OPEN "); serial_text(win->title); serial_text("\r\n");
    return 1;
}

int text_window_line(unsigned row, unsigned col, const char *text) {
    struct process *p = current_process();
    struct window *win = window_for(p);
    if (!win || win->kind != WINDOW_TEXT || row >= (unsigned)win->rows || col >= (unsigned)win->cols) return 0;
    unsigned pos = 0;
    while (col < (unsigned)win->cols && pos < TEXT_COLS && text[pos])
        win->lines[row][col++] = text[pos++];
    win->lines[row][col] = 0;
    present(area(win->x + 1, win->y + 38, win->w - 2, win->h - 39));
    return 1;
}

int text_window_clear(void) {
    struct process *p = current_process();
    struct window *win = window_for(p);
    if (!win || win->kind != WINDOW_TEXT) return 0;
    for (int r = 0; r < TEXT_ROWS; ++r)
        for (int c = 0; c <= TEXT_COLS; ++c) win->lines[r][c] = 0;
    present(area(win->x + 1, win->y + 38, win->w - 2, win->h - 39));
    return 1;
}

int show_note_page(const struct note_page *page) {
    if (!fb) return 0;
    struct process *p = current_process();
    if (!p) return 0;
    struct window *win = window_for(p);
    if (!win) {
        win = alloc_window(p, WINDOW_NOTE, page->name, 536, 342);
        if (!win) return 0;
    }
    struct note_state *n = &win->note;
    int opening = !n->open;
    unsigned row = 0, pos = 0;
    while (1) {
        unsigned next = note_next_line(page->text,page->length,pos);
        if (next > page->caret) break;
        pos = next; ++row;
    }
    if (opening || row < n->top) n->top = row < NOTE_ROWS ? 0 : row;
    if (row >= n->top+NOTE_ROWS) n->top = row+1-NOTE_ROWS;
    int old_row = n->caret_row, old_col = n->caret_col;
    n->caret_row = (int)(row-n->top);
    n->caret_col = (int)(page->caret-pos);
    int first_dirty = NOTE_ROWS, last_dirty = -1;
    if (!opening && (old_row != n->caret_row || old_col != n->caret_col)) {
        first_dirty = smaller(old_row,n->caret_row); last_dirty = larger(old_row,n->caret_row);
    }
    pos = 0;
    for (unsigned i = 0; i < n->top; ++i) pos = note_next_line(page->text,page->length,pos);
    for (int i = 0; i < NOTE_ROWS; ++i) {
        struct note_row *line = &n->rows[i];
        unsigned len = 0;
        while (pos+len < page->length && len < NOTE_COLUMNS && page->text[pos+len] != '\n') ++len;
        int changed = opening || line->length != len;
        line->start = pos; line->length = len;
        for (unsigned k = 0; k < len; ++k) {
            if (line->text[k] != page->text[pos+k]) changed = 1;
            line->text[k] = page->text[pos+k];
        }
        line->text[len] = 0;
        if (changed) { first_dirty = smaller(first_dirty,i); last_dirty = larger(last_dirty,i); }
        if (pos <= page->length) pos = note_next_line(page->text,page->length,pos);
    }
    unsigned old_status = n->status;
    n->status = page->status; n->length = page->length;
    if (opening) {
        for (unsigned i = 0; i < sizeof(n->name); ++i) n->name[i] = page->name[i];
        n->open = 1;
        update_clock();
        present(area(0,0,width,height));
        serial_text("SEVER EDITOR: OPEN "); serial_text(n->name); serial_text("\r\n");
    } else {
        if (last_dirty >= first_dirty)
            present(area(win->x+22,win->y+86+20*first_dirty,496,20*(last_dirty-first_dirty+1)));
        if (old_status != n->status) present(area(win->x+1,win->y+300,534,41));
    }
    return 1;
}

int note_event(void) {
    struct process *p = current_process();
    if (!p) return 27;
    struct window *win = window_for(p);
    if (!win) return 27;
    struct note_state *n = &win->note;
    for (;;) {
        struct input_event e;
        if (!process_pop_event(p, &e)) {
            process_block(p);
            if (p->cancelled) user_fault(256);
            continue;
        }
        if (e.key) return e.key;
        if (!(e.changed & 1)) continue;
        int x = win->x, y = win->y;
        if (hit(e.x,e.y,x+336,y+7,141,30)) return KEY_SAVE;
        if (hit(e.x,e.y,x+480,y,56,44)) return 27;
        if (n->status == NOTE_CONFIRM && hit(e.x,e.y,x+396,y+308,124,24)) return NOTE_DISCARD;
        if (hit(e.x,e.y,x+20,y+86,496,20*NOTE_ROWS)) {
            struct note_row *line = &n->rows[(e.y-y-86)/20];
            unsigned col = (unsigned)clamp((e.x-x-24+5)/10,(int)line->length);
            unsigned at = line->start+col;
            return NOTE_CLICK + (int)(at > n->length ? n->length : at);
        }
    }
}

int dismiss_note_window(void) {
    return 0;
}

static void add_file(const char *name) {
    if (count == MAX_FILES) return;
    unsigned n = 0;
    while (name[n] && n < sizeof(names[0])-1) {
        names[count][n] = name[n];
        ++n;
    }
    names[count++][n] = 0;
}

static void directory_error(const char *message) { folder_error = message; }

/* Notice hot-swapped media while the installer is visible. Keep the current
   selection and avoid repainting when the directory is identical. */
static unsigned media_count;
static int media_changed;
static const char *media_error;
static void media_problem(const char *message) { media_error=message; }
static void media_entry(const char *name) {
    if (media_count >= MAX_FILES) return;
    unsigned n=0;
    char *old = names[media_count++];
    while (name[n] && n<sizeof(names[0])-1) {
        if (old[n] != name[n]) media_changed = 1;
        old[n]=name[n]; ++n;
    }
    if (old[n]) media_changed=1;
    old[n]=0;
}

static void refresh_media(void) {
    const char *before = media_error;
    media_error=NULL; media_count=0; media_changed=0;
    media_directory(media_entry,media_problem);
    if (count != media_count || media_changed || before != media_error) {
        folder_error=media_error;
        selected=0; first=0; last_hit=0; ++directory_version;
    }
    count=media_count;
}

static void choose_source(int url) {
    serial_text(url ? "SEVER IMPORT: URL\r\n" : "SEVER IMPORT: FILE\r\n");
}

static void folder(int target) {
    ++directory_version;
    files_open = 1; menu_open = 0; location = target;
    files_z = ++next_z;
    focused_window = -1;
    count = 0; selected = 0; first = 0; last_hit = 0;
    folder_error = NULL;
    switch (location) {
    case HOME_FILES: home_list(add_file, directory_error); serial_text("SEVER DESKTOP: HOME\r\n"); break;
    case IMPORT_FILES:
        media_directory(add_file, directory_error); media_error=folder_error;
        serial_text("SEVER DESKTOP: IMPORT\r\n"); break;
    case INSTALLED_FILES: installed_list(add_file,directory_error); serial_text("SEVER DESKTOP: APPS\r\n"); break;
    default: cd_directory(add_file, directory_error); serial_text("SEVER DESKTOP: FILES\r\n");
    }
}

static const char *spawn_error(int code) {
    switch (code) {
    case -2: return "Too many windows open.";
    case -3: return "Program not found.";
    case -4: return "Cannot read program.";
    case -5: return "Invalid program image.";
    case -6: return "No free user address range.";
    case -7: return "Not enough memory.";
    default: return "Cannot start program.";
    }
}

static void refresh_home_list(void) {
    ++directory_version;
    location = HOME_FILES;
    count = 0; selected = 0; first = 0; last_hit = 0;
    folder_error = NULL;
    home_list(add_file, directory_error);
}

static void edit_home(const char *name) {
    int result = spawn_program("edit.app", name);
    if (result < 0) {
        folder_error = spawn_error(result);
        present(area(files_x(),files_y(),explorer.w,explorer.h));
    }
}

static void create_note(void) {
    /* The terminal may have created a note since this directory was displayed. */
    folder(1);
    if (folder_error) return;
    if (count >= NOTE_FILES) {
        folder_error = "Home folder is full.";
        return;
    }
    char name[32];
    for (unsigned index = 1; index <= count+1; ++index) {
        unsigned n = 0;
        const char *base = "note";
        while (*base) name[n++] = *base++;
        char buf[21];
        if (index > 1) {
            const char *suffix = decimal(index,buf);
            while (*suffix) name[n++] = *suffix++;
        }
        const char *ext = ".txt";
        while (*ext) name[n++] = *ext++;
        name[n] = 0;
        unsigned i = 0;
        for (; i < count; ++i) {
            unsigned k = 0;
            while (name[k] && name[k] == names[i][k]) ++k;
            if (name[k] == names[i][k]) break;
        }
        if (i == count) { edit_home(name); return; }
    }
}

static const char *open_file(void) {
    if ((unsigned)selected >= count) return NULL;
    const char *name = names[selected], *extension = "";
    if (location == HOME_FILES) { edit_home(name); return NULL; }
    if (location == IMPORT_FILES) {
        char wanted[96];
        unsigned i=0;
        do { wanted[i]=name[i]; } while(name[i++]);
        const char *error = install_app(wanted,1);
        if (error) { folder_error=error; ++directory_version; return NULL; }
        folder(INSTALLED_FILES);
        for (unsigned j=0; j<count; ++j) {
            unsigned k=0;
            while (wanted[k] && wanted[k] == names[j][k]) ++k;
            if (wanted[k] == names[j][k]) { selected=(int)j; break; }
        }
        if (selected >= ROWS) first=selected-ROWS+1;
        return NULL;
    }
    for (const char *p = name; *p; ++p) if (*p == '.') extension = p;
    int program = extension[0] == '.' && extension[1] == 'a' &&
                  extension[2] == 'p' && extension[3] == 'p' && !extension[4];
    const char *prefix = location == INSTALLED_FILES ? "run /apps/" : program ? "run " : "cat ";
    unsigned n = 0;
    while (*prefix) open_command[n++] = *prefix++;
    while (*name && n < sizeof(open_command)-1) open_command[n++] = *name++;
    open_command[n] = 0;
    return open_command;
}

static int twice(int hit_id) {
    uint64_t now = timer_ticks();
    int yes = last_hit == hit_id && now-last_click <= 55;
    last_hit = yes ? 0 : hit_id; last_click = now;
    return yes;
}

static void toggle_menu(void) {
    menu_open = !menu_open; menu_selection = 0;
    if (menu_open) serial_text("SEVER DESKTOP: START\r\n");
}

static const char *click(void) {
    int x = bar_x(), y = height-TASK_SIZE;
    if (inside(x, y, 48, 48)) { toggle_menu(); return NULL; }
    if (inside(x+48, y, 48, 48)) { folder(0); return NULL; }
    if (inside(x+96, y, 48, 48)) return "";
    int slot = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (!windows[i].open) continue;
        int bx = bar_x() + 144 + 4 + slot * 92;
        if (bx + 88 > width) break;
        if (inside(bx, height-44, 88, 40)) { focus_window(i); return NULL; }
        ++slot;
    }
    if (menu_open) {
        x = menu_x(); y = menu_y();
        if (inside(x+20,y+169,322,24)) { folder(IMPORT_FILES); return NULL; }
        if (inside(x+176, y+84, 142, 82)) return "";
        if (inside(x+24, y+84, 142, 82)) folder(0);
        else if (!inside(x, y, menu.w, menu.h)) menu_open = 0;
        return NULL;
    }
    struct layer layers[MAX_WINDOWS + 1];
    int n = 0;
    if (files_open) layers[n++] = (struct layer){1, 0, files_z};
    for (int i = 0; i < MAX_WINDOWS; ++i)
        if (windows[i].open) layers[n++] = (struct layer){0, i, windows[i].z};
    for (int i = 0; i < n; ++i)
        for (int j = i+1; j < n; ++j)
            if (layers[j].z > layers[i].z) { struct layer t = layers[i]; layers[i] = layers[j]; layers[j] = t; }
    for (int k = 0; k < n; ++k) {
        if (layers[k].explorer) {
            x = files_x(); y = files_y();
            if (!inside(x, y, explorer.w, explorer.h)) continue;
            if (inside(x+480, y, 55, 49)) { files_open = 0; return NULL; }
            if (location == HOME_FILES && inside(x+381, y+62, 132, 26)) { create_note(); return NULL; }
            if (location == IMPORT_FILES && inside(x+173,y+62,112,26)) { choose_source(0); return NULL; }
            if (location == IMPORT_FILES && inside(x+288,y+62,112,26)) { choose_source(1); return NULL; }
            if (location == IMPORT_FILES && inside(x+403,y+62,112,26)) return open_file();
            if (inside(x+2, y+96, 154, 42)) { folder(0); return NULL; }
            if (inside(x+2, y+143, 154, 42)) { folder(1); return NULL; }
            if (inside(x+2, y+189, 154, 42)) { folder(IMPORT_FILES); return NULL; }
            if (inside(x+2, y+235, 154, 42)) { folder(INSTALLED_FILES); return NULL; }
            if (count > ROWS && inside(x+522, y+102, 12, ROWS*27)) {
                int index = (my-y-102)*(int)count/(ROWS*27);
                first = clamp(index-ROWS/2, (int)count-ROWS);
                selected = index;
                last_hit = 0;
                return NULL;
            }
            if (inside(x+172, y+102, 350, ROWS*27)) {
                int index = first+(my-y-102)/27;
                if ((unsigned)index < count) {
                    selected = index;
                    if (twice(4+index)) return open_file();
                }
            }
            return NULL;
        } else {
            struct window *win = &windows[layers[k].index];
            if (!inside(win->x, win->y, win->w, win->h)) continue;
            focus_window(layers[k].index);
            struct process *p = process_by_pid(win->pid);
            if (p) {
                int close_x = win->kind == WINDOW_NOTE ? win->x + 480 : win->x + win->w - 40;
                int close_w = win->kind == WINDOW_NOTE ? 56 : 40;
                int close_h = win->kind == WINDOW_NOTE ? 44 : 36;
                if (inside(close_x, win->y, close_w, close_h)) {
                    struct input_event key = {.key = 27};
                    process_deliver(p, key);
                } else {
                    struct input_event press = {.key = 0, .buttons = 1, .changed = 1, .x = mx, .y = my};
                    process_deliver(p, press);
                }
            }
            return NULL;
        }
    }
    if (inside(12, 20, 106, 64) && twice(1)) { folder(0); return NULL; }
    if (inside(12, 104, 106, 64) && twice(2)) return "";
    return NULL;
}

static const char *handle_event(const struct input_event *e) {
    if (e->key == KEY_CLOCK) {
        if (update_clock()) present(area(width-78,height-30,60,14));
        if (files_open && location == IMPORT_FILES && !menu_open) {
            struct view_state old = state();
            refresh_media();
            update_view(old);
        }
        return NULL;
    }
    if (e->key < 0) return NULL;
    if (!e->key) {
        int old_x = mx, old_y = my;
        int pressed = move(e);
        update_pointer(old_x, old_y);
        return pressed ? click() : NULL;
    }
    if (e->key == KEY_SWITCH) { switch_window(); return NULL; }
    if (e->key == KEY_ABORT) {
        if (focused_window >= 0 && windows[focused_window].open) {
            struct process *p = process_by_pid(windows[focused_window].pid);
            if (p) { p->cancelled = 1; process_wake(p); }
        }
        return NULL;
    }
    if (e->key == KEY_START) { toggle_menu(); return NULL; }
    if (focused_window < 0 || !windows[focused_window].open) {
        if (e->key == ' ') { toggle_menu(); return NULL; }
        if (e->key == 't' || e->key == 'T') return "";
        if (e->key == 'f' || e->key == 'F') { folder(0); return NULL; }
    }
    if (menu_open) {
        if (e->key == 9 || e->key == KEY_DOWN) menu_selection = (menu_selection+1)%3;
        else if (e->key == KEY_UP) menu_selection = (menu_selection+2)%3;
        else if (e->key == 13) {
            if (menu_selection == 1) return "";
            folder(menu_selection == 2 ? IMPORT_FILES : BOOT_FILES);
        } else if (e->key == 27) menu_open = 0;
        return NULL;
    }
    if (focused_window >= 0 && windows[focused_window].open) {
        struct process *p = process_by_pid(windows[focused_window].pid);
        if (p) process_deliver(p, *e);
        return NULL;
    }
    if (e->key == 27) {
        if (files_open) files_open = 0;
        return NULL;
    }
    if (files_open) {
        if (location == IMPORT_FILES && (e->key == 'o' || e->key == 'u')) choose_source(e->key == 'u');
        if (location == HOME_FILES && e->key == KEY_NEW) create_note();
        if (e->key == 9) folder((location+1)%4);
        if (e->key == KEY_UP && selected > 0) --selected;
        if (e->key == KEY_DOWN && selected+1 < (int)count) ++selected;
        if (selected < first) first = selected;
        if (selected >= first+ROWS) first = selected-ROWS+1;
        if (e->key == 13) return open_file();
    }
    return NULL;
}

const char *open_desktop(const struct screen *screen) {
    if (!fb) {
        fb = screen; width = screen->width; height = screen->height;
        mx = width/2; my = height/2;
    }
    menu_open = 0; last_hit = 0;
    update_clock();
    present(area(0,0,width,height));
    serial_text("SEVER NATIVE: DESKTOP READY\r\n");
    for (;;) {
        __asm__ volatile("sti" ::: "memory");
        if (update_clock()) present(area(width-78,height-30,60,14));
        wake_sleepers();
        struct input_event e;
        while (poll_input(&e)) {
            struct view_state old = state();
            const char *launch = handle_event(&e);
            if (launch) { return_to_terminal = 0; return launch; }
            update_view(old);
        }
        if (run_ready_process()) {
            if (desktop_take_refresh() && files_open && location == HOME_FILES) {
                refresh_home_list();
                present(area(files_x(),files_y(),explorer.w,explorer.h));
            }
            if (return_to_terminal && !any_window_open() && !files_open) {
                return_to_terminal = 0;
                return "";
            }
            continue;
        }
        e = read_input();
        struct view_state old = state();
        const char *launch = handle_event(&e);
        if (launch) { return_to_terminal = 0; return launch; }
        update_view(old);
    }
}

void draw_terminal_frame(const struct screen *screen) {
    if (!fb) return; /* Small displays keep the compact console. */
    frame_fill(0, 0, width, height, 0x181818);
    frame_fill(0, 0, width, 44, 0x243448);
    draw_text(screen, "Terminal", 23, 15, 2, 0xffffff);
    draw_text(screen, "X", width-31, 15, 2, 0xffffff);
    draw_text(screen, "Esc  /  Desktop", 32, 90, 2, 0xbcbcbc);
}

int terminal_mouse(const struct input_event *e) {
    return fb && move(e) && inside(width-48, 0, 48, 44);
}

void desktop_fuzz(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    char text[NOTE_BYTES + 1];
    for (unsigned round = 0; round < 512; ++round) {
        unsigned length = (unsigned)(security_random() % (NOTE_BYTES + 1));
        for (unsigned i = 0; i < length; ++i) {
            uint64_t r = security_random();
            text[i] = (r & 1) ? '\n' : (char)(' ' + (r >> 8) % 95);
        }
        unsigned start = length ? (unsigned)(security_random() % (length + 1)) : 0;
        unsigned next = note_next_line(text, length, start);
        unsigned end = note_line_end(text, length, start);
        if (next > start && next <= length + 1 && end >= start && end <= length) ++passed; else ++failed;
    }
    if (fb) {
        for (unsigned round = 0; round < 256; ++round) {
            struct input_event e;
            for (unsigned i = 0; i < sizeof(e); ++i) ((uint8_t *)&e)[i] = 0;
            uint64_t r = security_random();
            e.absolute = (int)(r & 1);
            e.x = (int)(int16_t)(r >> 8);
            e.y = (int)(int16_t)(r >> 24);
            e.dx = (int)(int8_t)(r >> 40);
            e.dy = (int)(int8_t)(r >> 48);
            handle_event(&e);
            if (mx >= 0 && mx < width && my >= 0 && my < height) ++passed; else ++failed;
        }
    }
    show(failed ? "GUI fuzz: FAIL" : "GUI fuzz: OK");
    serial_text("SEVER NATIVE: FUZZ gui passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
