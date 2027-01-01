// SPDX-License-Identifier: GPL-3.0-or-later
// user32: one main window on the Mac, any number of windows the program believes in, messages, input, cursors, clipboard.
#include "win.h"
#include "gdi.h"
#include <ctype.h>
#include <unistd.h>

typedef struct Class { char name[64]; u32 proc, style, cursor, icon, brush, inst, extra, cextra[8]; bool wide; struct Class *next; } Class;
typedef struct Win {
    bool used, visible, dirty, dialog, ended, wide; Class *cls;
    u32 proc, style, ex, id, parent, user, inst, dlgproc, result; u32 extra[32];
    int x, y, w, h; char text[256];
} Win;
static Class *classes;
static Win wins[256];
#define HW(k) (0x10000u + 4 * (k))
static Win *win(u32 h) { u32 k = (h - 0x10000) / 4; return h >= 0x10000 && k < 256 && wins[k].used ? &wins[k] : NULL; }
static u32 mainw, focus, capture, active;
static bool app_active = true;
static int mx, my;
static u8 keys_now[256], keys_msg[256], key_hit[256];
static u16 chars[256];
u32 main_window(void) { return mainw; }
void win_size(int *w, int *h) { Win *m = win(mainw); *w = m ? m->w : 1024; *h = m ? m->h : 768; }

// ---------------------------------------------------------------- the queue
static Msg q[1024]; static u32 qr, qw;
static pthread_mutex_t qm = PTHREAD_MUTEX_INITIALIZER;
static void put(Msg m) {
    m.time = ticks();
    pthread_mutex_lock(&qm);
    Msg *l = qw != qr ? &q[(qw - 1) % 1024] : NULL;
    if (l && m.msg == 0x200 && l->msg == 0x200 && l->hwnd == m.hwnd) *l = m;                    // moves run together
    else if (qw - qr < 1024) q[qw++ % 1024] = m;
    pthread_mutex_unlock(&qm);
    kernel_wake();
}
void post_msg(u32 hwnd, u32 msg, u32 wp, u32 lp) { put((Msg){hwnd, msg, wp, lp, 0, mx, my}); }
extern bool drive_on;
static u8 left_of(u32 vk) { vk &= 255; return vk >= 0x10 && vk <= 0x12 ? 0xa0 + 2 * (vk - 0x10) : vk; }      // Shift, Ctrl, Alt: also the left one
void drive_input(u32 msg, u32 wp, u32 lp, int x, int y) {
    if (msg >= 0x200 && msg <= 0x20e) { mx = x; my = y; }
    if (!mainw) return;
    if (msg == 0x102) { chars[lp & 255] = wp; return; }                                             // the character the next key gives
    if (msg == 0x100 || msg == 0x104) { keys_now[wp & 255] = keys_now[left_of(wp)] = 0x80; key_hit[wp & 255] = 1; }
    if (msg == 0x101 || msg == 0x105) keys_now[wp & 255] = keys_now[left_of(wp)] = 0;
    static const struct { u16 m; u8 vk, down; } b[] = {{0x201, 1, 1}, {0x203, 1, 1}, {0x202, 1, 0}, {0x204, 2, 1}, {0x206, 2, 1}, {0x205, 2, 0}, {0x207, 4, 1}, {0x208, 4, 0}};
    for (int k = 0; k < 8; k++) if (msg == b[k].m) { keys_now[b[k].vk] = b[k].down ? 0x80 : 0; if (b[k].down) key_hit[b[k].vk] = 1; }
    put((Msg){msg >= 0x200 ? capture ? capture : mainw : focus ? focus : mainw, msg, wp, lp, 0, mx, my});
}
void msg_input(u32 msg, u32 wp, u32 lp, int x, int y) { extern bool mac_testing; if (!drive_on || mac_testing) drive_input(msg, wp, lp, x, y); }
void user_front(bool on);
void user_active(bool on) { if (!drive_on) user_front(on); }
void user_front(bool on) {
    if (app_active == on) return;
    app_active = on;
    if (!on) memset(keys_now, 0, sizeof keys_now);
    if (!mainw) return;
    post_msg(mainw, 0x1c, on, 0); post_msg(mainw, 6, on, 0); post_msg(mainw, on ? 7 : 8, 0, 0);
}
static bool has_msg(void) { return qr != qw; }
static u32 paint_win(void) { for (int k = 0; k < 256; k++) if (wins[k].used && wins[k].visible && wins[k].dirty) return HW(k); return 0; }

static u32 defproc(Ctx *c, u32 h, u32 m, u32 wp, u32 lp);
static u32 send(u32 h, u32 m, u32 wp, u32 lp) {
    Win *w = win(h);
    if (!w) return 0;
    if (!w->proc) return 0;
    return guest_call(w->proc, 4, h, m, wp, lp);
}
API(user32, SendMessageA, 4) { return send(a[0], a[1], a[2], a[3]); }
API(user32, SendMessageW, 4) { return send(a[0], a[1], a[2], a[3]); }
API(user32, SendMessageCallbackA, 6) { u32 r = send(a[0], a[1], a[2], a[3]); if (a[4]) guest_call(a[4], 4, a[0], a[1], a[5], r); return 1; }
API(user32, PostMessageA, 4) { post_msg(a[0], a[1], a[2], a[3]); return 1; }
API(user32, PostQuitMessage, 1) { post_msg(0, 0x12, a[0], 0); return 0; }
static void track(const Msg *m) {
    u32 v = m->wp & 255;
    if (m->msg == 0x100 || m->msg == 0x104) { keys_msg[v] = 0x80 | ((keys_msg[v] & 1) ^ (keys_msg[v] & 0x80 ? 0 : 1)); }
    if (m->msg == 0x101 || m->msg == 0x105) keys_msg[v] &= 1;
    if (m->msg >= 0x100 && m->msg <= 0x105) keys_msg[left_of(v)] = keys_msg[v];
    if (m->msg == 0x201 || m->msg == 0x203) keys_msg[1] |= 0x80; if (m->msg == 0x202) keys_msg[1] &= 1;
    if (m->msg == 0x204 || m->msg == 0x206) keys_msg[2] |= 0x80; if (m->msg == 0x205) keys_msg[2] &= 1;
    if (m->msg == 0x207) keys_msg[4] |= 0x80; if (m->msg == 0x208) keys_msg[4] &= 1;
}
volatile bool quit_soon;
static u32 msg_hook;                                       // WH_GETMESSAGE, one is enough so far
static bool take_raw(u32 out, u32 hwnd, u32 lo, u32 hi, bool remove) {
    if (quit_soon) { logf_("[exit] from the Mac side"); mac_quit(0); }
    pthread_mutex_lock(&qm);
    for (u32 k = qr; k != qw; k++) {
        Msg m = q[k % 1024];
        if (hwnd && hwnd != INVALID && m.hwnd != hwnd) continue;
        if ((lo || hi) && (m.msg < lo || m.msg > hi) && m.msg != 0x12) continue;
        if (remove) { for (u32 j = k; j != qr; j--) q[j % 1024] = q[(j - 1) % 1024]; qr++; }
        pthread_mutex_unlock(&qm);
        if (remove) track(&m);
        w32(out, m.hwnd); w32(out + 4, m.msg); w32(out + 8, m.wp); w32(out + 12, m.lp); w32(out + 16, m.time); w32(out + 20, m.x); w32(out + 24, m.y);
        return true;
    }
    pthread_mutex_unlock(&qm);
    u32 p = paint_win();
    if (p && (!hwnd || hwnd == p) && ((!lo && !hi) || (lo <= 15 && hi >= 15))) { memset(P(out), 0, 28); w32(out, p); w32(out + 4, 15); w32(out + 16, ticks()); return true; }
    return false;
}
static bool take_msg(u32 out, u32 hwnd, u32 lo, u32 hi, bool remove) { bool r = take_raw(out, hwnd, lo, hi, remove); if (r && msg_hook) guest_call(msg_hook, 3, 0, remove, out); return r; }
API(user32, SetWindowsHookExW, 4) { if (a[0] != 3 || msg_hook) { logf_("[user] hook %d is not there", a[0]); return 0; } msg_hook = a[1]; return 0x7e01; }
API(user32, UnhookWindowsHookEx, 1) { if (a[0] == 0x7e01) msg_hook = 0; return 1; }
API(user32, CallNextHookEx, 4) { return 0; }
API(user32, VkKeyScanW, 1) {                               // as on a US keyboard
    u32 w = a[0] & 0xffff; if (w >= 'a' && w <= 'z') return w - 32; if (w >= 'A' && w <= 'Z') return w | 0x100; if (w >= '0' && w <= '9') return w; if (w == ' ') return 0x20;
    static const char p[] = "`-=[]\\;',./", s[] = "~_+{}|:\"<>?", d[] = ")!@#$%^&*("; static const u8 v[] = {0xc0, 0xbd, 0xbb, 0xdb, 0xdd, 0xdc, 0xba, 0xde, 0xbc, 0xbe, 0xbf}; const char *q;
    if (w < 128 && w) { if ((q = strchr(p, w))) return v[q - p]; if ((q = strchr(s, w))) return v[q - s] | 0x100; if ((q = strchr(d, w))) return '0' + (u32)(q - d) | 0x100; }
    return 0xffff;
}
API(user32, PeekMessageA, 5) { return take_msg(a[0], a[1], a[2], a[3], a[4] & 1); }
API(user32, PeekMessageW, 5) { return take_msg(a[0], a[1], a[2], a[3], a[4] & 1); }
API(user32, GetMessageA, 4) { while (!take_msg(a[0], a[1], a[2], a[3], true)) wait_objects(c, 0, NULL, false, INFINITE_, has_msg); return r32(a[0] + 4) != 0x12; }
API(user32, WaitMessage, 0) { if (!paint_win()) wait_objects(c, 0, NULL, false, INFINITE_, has_msg); return 1; }
API(user32, MsgWaitForMultipleObjects, 5) { return wait_objects(c, a[0], P(a[1]), a[2], a[3], has_msg); }
API(user32, TranslateMessage, 1) {
    u32 m = r32(a[0] + 4), v = r32(a[0] + 8);
    if (m != 0x100 && m != 0x104) return 0;
    u16 ch = chars[r32(a[0] + 12) >> 16 & 255];
    if (!ch) return 0;
    if (ch >= 0x80) ch = u16_to_cp(ch, NULL);
    (void)v; Msg n = {r32(a[0]), m == 0x100 ? 0x102 : 0x106, ch, r32(a[0] + 12), ticks(), mx, my};
    pthread_mutex_lock(&qm); if (qw - qr < 1024) q[--qr % 1024] = n; pthread_mutex_unlock(&qm);    // next in line
    return 1;
}
API(user32, DispatchMessageA, 1) { return send(r32(a[0]), r32(a[0] + 4), r32(a[0] + 8), r32(a[0] + 12)); }
API(user32, DispatchMessageW, 1) { return send(r32(a[0]), r32(a[0] + 4), r32(a[0] + 8), r32(a[0] + 12)); }
API(user32, GetMessagePos, 0) { return my << 16 | (mx & 0xffff); }

// ---------------------------------------------------------------- classes and windows
static char *text_(u32 p, bool wide, char *b, size_t n) { return !p ? strcpy(b, "") : wide ? utf8_w(P(p), b, n) : utf8_a(S(p), b, n); }
static u32 reg_class(u32 s, bool wide) {                     // from style on
    Class *k = calloc(1, sizeof *k); char t[64];
    k->style = r32(s); k->proc = r32(s + 4); k->extra = r32(s + 12); k->inst = r32(s + 16); k->icon = r32(s + 20); k->cursor = r32(s + 24); k->brush = r32(s + 28); k->wide = wide;
    u32 n = r32(s + 36); if (n < 0x10000) snprintf(k->name, 64, "#%u", n); else snprintf(k->name, 64, "%s", text_(n, wide, t, 64));
    k->next = classes; classes = k;
    return 0xc001;
}
API(user32, RegisterClassA, 1) { return reg_class(a[0], false); }
API(user32, RegisterClassExA, 1) { return reg_class(a[0] + 4, false); }
API(user32, RegisterClassExW, 1) { return reg_class(a[0] + 4, true); }
API(user32, UnregisterClassA, 2) { return 1; }
static Class *find_class(const char *n) { for (Class *k = classes; k; k = k->next) if (!strcasecmp(k->name, n)) return k; return NULL; }
static u32 new_win(Win **o) { for (int k = 1; k < 256; k++) if (!wins[k].used) { memset(&wins[k], 0, sizeof wins[k]); wins[k].used = true; *o = &wins[k]; return HW(k); } fatal("too many windows"); }
// Windows sends WM_ACTIVATE each time another of the program's windows comes to the front. The games' splash is a dialog: the main
// window loses the front to it and gets it back when it closes, and Civ IV and Warlords learn only then that they are in front.
static void activate(u32 h) {
    if (active == h) return;
    u32 o = active; active = h;
    if (win(o)) { send(o, 6, 0, h); if (focus == o) { focus = 0; send(o, 8, h, 0); } }
    if (win(h) && active == h) { send(h, 6, 1, o); if (active == h) { focus = h; if (!win(h)->dialog) send(h, 7, o, 0); } }
}
static void to_main(u32 h) {                                 // this one gets the Mac's window
    mainw = focus = active = h;
    Win *w = win(h);
    mac_window(w->w, w->h, w->text, true);
}
static u32 create(Ctx *c, u32 *a, bool wide) {              // ex, class, title, style, x, y, w, h, parent, menu, instance, param
    char cn[64], tx[256];
    if (a[1] < 0x10000) strcpy(cn, "#49153"); else text_(a[1], wide, cn, 64);
    Class *k = a[1] == 0xc001 ? classes : find_class(cn);
    Win *w; u32 h = new_win(&w);
    w->cls = k; w->proc = k ? k->proc : 0; w->wide = wide;
    w->ex = a[0]; w->style = a[3]; w->x = (i32)a[4] == (i32)0x80000000 ? 0 : a[4]; w->y = (i32)a[5] == (i32)0x80000000 ? 0 : a[5];
    w->w = (i32)a[6] == (i32)0x80000000 ? 1024 : a[6]; w->h = (i32)a[7] == (i32)0x80000000 ? 768 : a[7];
    w->parent = a[8]; w->id = a[9]; w->inst = a[10]; snprintf(w->text, 256, "%s", text_(a[2], wide, tx, 256));
    w->visible = a[3] >> 28 & 1; w->dirty = true;
    logf_("[window] %08x %s \"%s\" %dx%d at %d,%d style %08x parent %x", h, cn, w->text, w->w, w->h, w->x, w->y, w->style, w->parent);
    if (!w->proc) return h;
    u32 cs = galloc(48);
    w32(cs, a[11]); w32(cs + 4, a[10]); w32(cs + 8, a[9]); w32(cs + 12, a[8]); w32(cs + 16, w->h); w32(cs + 20, w->w); w32(cs + 24, w->y); w32(cs + 28, w->x); w32(cs + 32, a[3]); w32(cs + 36, a[2]); w32(cs + 40, a[1]); w32(cs + 44, a[0]);
    if (!send(h, 0x81, 0, cs)) { gfree(cs); w->used = false; return 0; }
    u32 r = galloc(64); w32(r + 8, w->w); w32(r + 12, w->h); send(h, 0x83, 0, r); gfree(r);
    if ((i32)send(h, 1, 0, cs) == -1) { gfree(cs); w->used = false; return 0; }
    gfree(cs);
    if (!mainw && !w->parent && (w->visible || !(w->style & 0x40000000))) to_main(h);
    if (w->visible) { send(h, 0x18, 1, 0); if (h == mainw) { send(h, 0x1c, 1, 0); send(h, 6, 1, 0); send(h, 7, 0, 0); } send(h, 5, 0, w->h << 16 | w->w); send(h, 3, 0, w->y << 16 | (w->x & 0xffff)); }
    return h;
}
API(user32, CreateWindowExA, 12) { return create(c, a, false); }
API(user32, CreateWindowExW, 12) { return create(c, a, true); }
API(user32, DestroyWindow, 1) {
    Win *w = win(a[0]); if (!w) return 0;
    send(a[0], 2, 0, 0);
    for (int k = 1; k < 256; k++) if (wins[k].used && wins[k].parent == a[0] && &wins[k] != w) { u32 h = HW(k); user32_DestroyWindow(c, &h); }
    send(a[0], 0x82, 0, 0);
    w->used = false;
    if (active == a[0] && mainw != a[0]) { active = 0; activate(mainw); }
    if (focus == a[0]) focus = mainw; if (capture == a[0]) capture = 0;
    if (mainw == a[0]) { mainw = focus = active = 0; mac_show(false); }
    return 1;
}
static void moved(u32 h, Win *w, int x, int y, int nw, int nh, u32 fl) {
    bool mv = !(fl & 2) && (x != w->x || y != w->y), sz = !(fl & 1) && (nw != w->w || nh != w->h);
    if (mv) { w->x = x; w->y = y; } if (sz) { w->w = nw; w->h = nh; }
    if (fl & 0x40) w->visible = true; if (fl & 0x80) w->visible = false;
    if (h == mainw && (sz || fl & 0x40)) { mac_window(w->w, w->h, w->text, true); if (fl & 0x40) mac_show(true); }
    u32 p = galloc(28); w32(p, h); w32(p + 8, w->x); w32(p + 12, w->y); w32(p + 16, w->w); w32(p + 20, w->h); w32(p + 24, fl); send(h, 0x47, 0, p); gfree(p);
    w->dirty = true;
}
static u32 defproc(Ctx *c, u32 h, u32 m, u32 wp, u32 lp) {
    Win *w = win(h); if (!w) return 0;
    switch (m) {
    case 0x81: return 1;
    case 0x47: { u32 fl = r32(lp + 24); if (!(fl & 2)) send(h, 3, 0, w->y << 16 | (w->x & 0xffff)); if (!(fl & 1)) send(h, 5, 0, w->h << 16 | (w->w & 0xffff)); return 0; }
    case 0x10: user32_DestroyWindow(c, &h); return 0;
    case 0x0f: w->dirty = false; return 0;
    case 0x14: return 1;
    case 0x84: return 1;                                    // the client area
    case 0x20: if (w->cls && w->cls->cursor && (lp & 0xffff) == 1) { u32 k = w->cls->cursor; extern u32 set_cursor(u32); set_cursor(k); return 1; } return 0;
    case 0x0c: { char t[256]; snprintf(w->text, 256, "%s", text_(lp, w->wide, t, 256)); return 1; }
    case 0x0d: return w->wide ? put_w(w->text, P(lp), wp) : put_a(w->text, S(lp), wp);
    case 0x0e: return (u32)strlen(w->text);
    case 0x21: return 1;
    }
    return 0;
}
API(user32, DefWindowProcA, 4) { return defproc(c, a[0], a[1], a[2], a[3]); }
API(user32, DefWindowProcW, 4) { return defproc(c, a[0], a[1], a[2], a[3]); }
API(user32, CallWindowProcA, 5) { return guest_call(a[0], 4, a[1], a[2], a[3], a[4]); }
API(user32, ShowWindow, 2) {
    Win *w = win(a[0]); if (!w) return 0;
    bool was = w->visible, on = a[1] != 0; w->visible = on;
    if (on) w->style |= 0x10000000; else w->style &= ~0x10000000;
    if (!mainw && !w->parent && on && !w->dialog) to_main(a[0]);
    if (a[0] == mainw && on != was) { mac_show(on); if (on) { send(a[0], 0x18, 1, 0); send(a[0], 0x1c, 1, 0); send(a[0], 6, 1, 0); send(a[0], 7, 0, 0); send(a[0], 5, 0, w->h << 16 | w->w); } }
    if (w->dialog && on != was) { if (on) activate(a[0]); else if (active == a[0]) activate(mainw); }
    w->dirty = on; return was;
}
void show_main(void) {                                       // Direct3D shows the window itself when it takes the full screen; Civ IV relies on that
    Win *w = win(mainw); if (!w) return;
    w->visible = true; w->style |= 0x10000000; mac_show(true);
}
API(user32, UpdateWindow, 1) { Win *w = win(a[0]); if (w && w->visible && w->dirty) send(a[0], 15, 0, 0); return 1; }
API(user32, SetWindowPos, 7) { Win *w = win(a[0]); if (!w) return 0; moved(a[0], w, a[2], a[3], a[4], a[5], a[6]); return 1; }
API(user32, MoveWindow, 6) { Win *w = win(a[0]); if (!w) return 0; moved(a[0], w, a[1], a[2], a[3], a[4], 0); return 1; }
API(user32, IsWindow, 1) { return win(a[0]) != NULL; }
API(user32, IsWindowVisible, 1) { Win *w = win(a[0]); return w && w->visible; }
API(user32, IsIconic, 1) { return 0; }
API(user32, FindWindowA, 2) { return 0; }                    // looks for a second copy of itself
API(user32, GetForegroundWindow, 0) { return app_active ? mainw : 0; }
API(user32, SetForegroundWindow, 1) { Win *w = win(a[0]); if (w && w->visible && !w->parent) activate(a[0]); return 1; }
API(user32, GetActiveWindow, 0) { return app_active ? active : 0; }
// Mods look for the game's window this way. The callback may open or close windows.
static u32 each_window(u32 call, u32 with) { for (int k = 1; k < 256; k++) if (wins[k].used && !wins[k].parent && !guest_call(call, 2, HW(k), with)) return 0; return 1; }
API(user32, EnumWindows, 2) { return each_window(a[0], a[1]); }
API(user32, EnumThreadWindows, 3) { return each_window(a[1], a[2]); }
API(user32, GetTopWindow, 1) { return 0; }
API(user32, GetWindow, 2) { return 0; }
API(user32, GetParent, 1) { Win *w = win(a[0]); return w ? w->parent : 0; }
API(user32, GetDesktopWindow, 0) { return 0x10000; }
API(user32, SetFocus, 1) { u32 o = focus; focus = a[0]; return o; }
API(user32, GetFocus, 0) { return focus; }
API(user32, SetCapture, 1) { u32 o = capture; capture = a[0]; return o; }
API(user32, ReleaseCapture, 0) { capture = 0; return 1; }
API(user32, GetCapture, 0) { return capture; }
API(user32, GetWindowThreadProcessId, 2) { if (a[1]) w32(a[1], 0x1000); return 0x100; }
static void area(u32 h, int *x, int *y, int *w, int *k) { Win *v = win(h); if (h == 0x10000 || !v) { *x = *y = 0; mac_screen(w, k); return; } *x = v->x; *y = v->y; *w = v->w; *k = v->h; if (h == mainw) *x = *y = 0; }
static void rect(u32 p, int l, int t, int r, int b) { w32(p, l); w32(p + 4, t); w32(p + 8, r); w32(p + 12, b); }
API(user32, GetClientRect, 2) { int x, y, w, h; area(a[0], &x, &y, &w, &h); rect(a[1], 0, 0, w, h); return 1; }
API(user32, GetWindowRect, 2) { int x, y, w, h; area(a[0], &x, &y, &w, &h); rect(a[1], x, y, x + w, y + h); return 1; }
API(user32, GetWindowInfo, 2) { int x, y, w, h; area(a[0], &x, &y, &w, &h); Win *v = win(a[0]); rect(a[1] + 4, x, y, x + w, y + h); rect(a[1] + 20, x, y, x + w, y + h); w32(a[1] + 36, v ? v->style : 0); w32(a[1] + 40, v ? v->ex : 0); w32(a[1] + 44, 1); w32(a[1] + 48, 0); w32(a[1] + 52, 0); w32(a[1] + 56, 0x501); return 1; }
API(user32, ClientToScreen, 2) { int x, y, w, h; area(a[0], &x, &y, &w, &h); w32(a[1], r32(a[1]) + x); w32(a[1] + 4, r32(a[1] + 4) + y); return 1; }
API(user32, ScreenToClient, 2) { int x, y, w, h; area(a[0], &x, &y, &w, &h); w32(a[1], r32(a[1]) - x); w32(a[1] + 4, r32(a[1] + 4) - y); return 1; }
API(user32, AdjustWindowRect, 3) { return 1; }
API(user32, AdjustWindowRectEx, 4) { return 1; }
static u32 *slot(Win *w, i32 k) {
    switch (k) { case -4: return &w->proc; case -6: return &w->inst; case -8: return &w->parent; case -12: return &w->id; case -16: return &w->style; case -20: return &w->ex; case -21: return &w->user; }
    if (k >= 0 && k < 128) return &w->extra[k / 4];
    return NULL;
}
API(user32, GetWindowLongA, 2) { Win *w = win(a[0]); if (w && w->dialog && a[1] == 4) return w->dlgproc; u32 *s = w ? slot(w, a[1]) : NULL; return s ? *s : 0; }
API(user32, SetWindowLongA, 3) { Win *w = win(a[0]); u32 *s = w ? slot(w, a[1]) : NULL; if (!s) return 0; if (w->dialog && a[1] == 0) w->result = a[2]; u32 o = *s; *s = a[2]; return o; }
API(user32, GetClassLongA, 2) { Win *w = win(a[0]); if (!w || !w->cls) return 0; switch ((i32)a[1]) { case -12: return w->cls->cursor; case -14: return w->cls->icon; case -10: return w->cls->brush; case -26: return w->cls->style; case -24: return w->cls->proc; } return 0; }
API(user32, SetClassLongA, 3) { Win *w = win(a[0]); if (!w || !w->cls) return 0; u32 *s = (i32)a[1] == -12 ? &w->cls->cursor : (i32)a[1] == -14 ? &w->cls->icon : (i32)a[1] == -10 ? &w->cls->brush : NULL; if (!s) return 0; u32 o = *s; *s = a[2]; return o; }
static u32 set_text(u32 h, u32 p, bool wide) { Win *w = win(h); char t[256]; if (!w) return 0; snprintf(w->text, 256, "%s", text_(p, wide, t, 256)); if (h == mainw) mac_title(w->text); else if (win(w->parent) && win(w->parent)->dialog) mac_loading(w->text); return 1; }
API(user32, SetWindowTextA, 2) { return set_text(a[0], a[1], false); }
API(user32, SetWindowTextW, 2) { return set_text(a[0], a[1], true); }
API(user32, GetWindowTextA, 3) { Win *w = win(a[0]); return w ? put_a(w->text, S(a[1]), a[2]) : 0; }
API(user32, GetWindowTextW, 3) { Win *w = win(a[0]); return w ? put_w(w->text, P(a[1]), a[2]) : 0; }
API(user32, GetWindowTextLengthA, 1) { Win *w = win(a[0]); return w ? put_a(w->text, NULL, 0) : 0; }
API(user32, GetWindowTextLengthW, 1) { Win *w = win(a[0]); return w ? put_w(w->text, NULL, 0) : 0; }
API(user32, SetWindowRgn, 3) { return 1; }
API(user32, InvalidateRect, 3) { Win *w = win(a[0]); if (w) w->dirty = true; return 1; }
API(user32, InvalidateRgn, 3) { Win *w = win(a[0]); if (w) w->dirty = true; return 1; }
API(user32, ValidateRect, 2) { Win *w = win(a[0]); if (w) w->dirty = false; return 1; }
API(user32, ValidateRgn, 2) { Win *w = win(a[0]); if (w) w->dirty = false; return 1; }
API(user32, GetUpdateRect, 3) { Win *w = win(a[0]); if (a[1]) rect(a[1], 0, 0, w && w->dirty ? w->w : 0, w && w->dirty ? w->h : 0); return w && w->dirty; }
API(user32, GetUpdateRgn, 3) { Win *w = win(a[0]); if (!w || !w->dirty) return 1; Region *r = region(a[1]); if (r) region_rect(r, 0, 0, w->w, w->h); return 2; }
API(user32, BeginPaint, 2) { Win *w = win(a[0]); if (!w) return 0; w->dirty = false; memset(P(a[1]), 0, 64); u32 dc = gdi_window_dc(w->w, w->h); w32(a[1], dc); rect(a[1] + 8, 0, 0, w->w, w->h); return dc; }
API(user32, EndPaint, 2) { gdi_delete(r32(a[1])); return 1; }
API(user32, GetDC, 1) { int x, y, w, h; area(a[0], &x, &y, &w, &h); return gdi_window_dc(w, h); }
API(user32, GetDCEx, 3) { return user32_GetDC(c, a); }
API(user32, GetWindowDC, 1) { return user32_GetDC(c, a); }
API(user32, ReleaseDC, 2) { gdi_delete(a[1]); return 1; }
API(user32, GetSystemMetrics, 1) {
    int w, h; mac_screen(&w, &h);
    switch (a[0]) { case 0: case 16: case 61: case 78: return w; case 1: case 17: case 62: case 79: return h; case 2: case 3: return 17; case 4: return 19; case 5: case 6: return 1; case 7: case 8: return 3; case 11: case 12: case 13: case 14: return 32; case 19: return 1; case 32: case 33: return 4; case 43: return 3; case 49: case 50: return 16; case 68: case 69: return 4; case 75: return 1; case 80: return 1; case 81: return 1; }
    return 0;
}
API(user32, SystemParametersInfoA, 4) {
    switch (a[0]) { case 0x30: { int w, h; mac_screen(&w, &h); rect(a[2], 0, 0, w, h); return 1; } case 0x68: w32(a[2], 3); return 1; case 0x62: case 0x64: w32(a[2], 4); return 1; case 0x66: w32(a[2], 400); return 1; case 0x10: w32(a[2], 0); return 1; }
    return 1;
}
API(user32, ChangeDisplaySettingsA, 2) { return 0; }
API(user32, TrackMouseEvent, 1) { return 1; }
API(user32, MessageBeep, 1) { return 1; }
API(user32, MessageBoxA, 4) {
    char t[256], b[4096]; utf8_a(a[2] ? S(a[2]) : "Error", t, 256); utf8_a(S(a[1]), b, 4096);
    logf_("[message] %s: %s", t, b);
    if (env("CIV_NOBOX")) return a[3] & 15 ? (a[3] & 15) >= 3 ? 6 : 1 : 1;
    int r; UNLOCKED(r = mac_message(t, b, a[3])); return r;
}
API(user32, LoadStringA, 4) { if (a[3]) M[a[2]] = 0; return 0; }
API(user32, FillRect, 3) { gdi_fill(a[0], P(a[1]), a[2]); return 1; }
API(user32, InvertRect, 2) { return 1; }

// ---------------------------------------------------------------- keys and mouse
API(user32, GetAsyncKeyState, 1) {
    u32 v = a[0] & 255; if (!app_active) return 0;
    u32 d = v == 0x10 ? keys_now[0xa0] | keys_now[0xa1] | keys_now[0x10] : v == 0x11 ? keys_now[0xa2] | keys_now[0xa3] | keys_now[0x11] : v == 0x12 ? keys_now[0xa4] | keys_now[0xa5] | keys_now[0x12] : keys_now[v];
    u32 r = (d ? 0x8000 : 0) | key_hit[v]; key_hit[v] = 0; return (u32)(i32)(int16_t)r;
}
API(user32, GetKeyState, 1) { u32 v = a[0] & 255; return (u32)(i32)(int16_t)((keys_msg[v] & 0x80 ? 0xff80 : 0) | (keys_msg[v] & 1)); }
API(user32, GetKeyboardState, 1) { memcpy(P(a[0]), keys_msg, 256); return 1; }
API(user32, SetKeyboardState, 1) { memcpy(keys_msg, P(a[0]), 256); return 1; }
static const u8 vk_scan[256] = {[8] = 14, [9] = 15, [13] = 28, [16] = 42, [17] = 29, [18] = 56, [19] = 69, [20] = 58, [27] = 1, [32] = 57, [33] = 73, [34] = 81, [35] = 79, [36] = 71, [37] = 75, [38] = 72, [39] = 77, [40] = 80, [45] = 82, [46] = 83,
    ['0'] = 11, ['1'] = 2, ['2'] = 3, ['3'] = 4, ['4'] = 5, ['5'] = 6, ['6'] = 7, ['7'] = 8, ['8'] = 9, ['9'] = 10, ['A'] = 30, ['B'] = 48, ['C'] = 46, ['D'] = 32, ['E'] = 18, ['F'] = 33, ['G'] = 34, ['H'] = 35, ['I'] = 23, ['J'] = 36, ['K'] = 37, ['L'] = 38, ['M'] = 50, ['N'] = 49, ['O'] = 24, ['P'] = 25, ['Q'] = 16, ['R'] = 19, ['S'] = 31, ['T'] = 20, ['U'] = 22, ['V'] = 47, ['W'] = 17, ['X'] = 45, ['Y'] = 21, ['Z'] = 44,
    [0x60] = 82, [0x61] = 79, [0x62] = 80, [0x63] = 81, [0x64] = 75, [0x65] = 76, [0x66] = 77, [0x67] = 71, [0x68] = 72, [0x69] = 73, [0x6a] = 55, [0x6b] = 78, [0x6d] = 74, [0x6e] = 83, [0x6f] = 53, [0x70] = 59, [0x71] = 60, [0x72] = 61, [0x73] = 62, [0x74] = 63, [0x75] = 64, [0x76] = 65, [0x77] = 66, [0x78] = 67, [0x79] = 68, [0x7a] = 87, [0x7b] = 88, [0x90] = 69,
    [0xa0] = 42, [0xa1] = 54, [0xa2] = 29, [0xa3] = 29, [0xa4] = 56, [0xa5] = 56, [0xba] = 39, [0xbb] = 13, [0xbc] = 51, [0xbd] = 12, [0xbe] = 52, [0xbf] = 53, [0xc0] = 41, [0xdb] = 26, [0xdc] = 43, [0xdd] = 27, [0xde] = 40};
int scan_of(int vk) { return vk_scan[vk & 255]; }
API(user32, MapVirtualKeyA, 2) {
    if (a[1] == 0) return vk_scan[a[0] & 255];
    if (a[1] == 1 || a[1] == 3) { for (int k = 8; k < 256; k++) if (vk_scan[k] == (a[0] & 255) && k != 0xa0 && k != 0xa2 && k != 0xa4) return k; return 0; }
    static const struct { u8 v; char c; } o[] = {{0xba, ';'}, {0xbb, '='}, {0xbc, ','}, {0xbd, '-'}, {0xbe, '.'}, {0xbf, '/'}, {0xc0, '`'}, {0xdb, '['}, {0xdc, '\\'}, {0xdd, ']'}, {0xde, '\''}};
    if (a[1] == 2) { if ((a[0] >= '0' && a[0] <= '9') || (a[0] >= 'A' && a[0] <= 'Z') || a[0] == 32 || a[0] == 13 || a[0] == 9 || a[0] == 8 || a[0] == 27) return a[0]; for (int k = 0; k < 11; k++) if (o[k].v == a[0]) return o[k].c; }
    return 0;
}
API(user32, SendInput, 3) { return a[0]; }
API(user32, GetDoubleClickTime, 0) { return 500; }
API(user32, GetCursorPos, 1) { w32(a[0], mx); w32(a[0] + 4, my); return 1; }
API(user32, SetCursorPos, 2) { mx = a[0]; my = a[1]; mac_warp(mx, my); return 1; }
API(user32, ClipCursor, 1) { return 1; }

// ---------------------------------------------------------------- cursors, icons, bitmaps
typedef struct Cur { int w, h, hx, hy; u8 *px; } Cur;       // RGBA
static Cur *curs[512]; static int ncur;
static u32 curh; static int shown;
static u32 add_cur(Cur k) { if (ncur == 512) return 0; curs[ncur] = malloc(sizeof k); *curs[ncur] = k; return 0x20000 + 4 * ncur++; }
static Cur *cur_(u32 h) { u32 k = (h - 0x20000) / 4; return h >= 0x20000 && k < (u32)ncur ? curs[k] : NULL; }
static void show_cur(void) { Cur *k = cur_(curh); if (shown < 0 || !curh) mac_cursor(NULL, 0, 0, 0, 0); else if (!k) mac_cursor((u8 *)"", 0, 0, 0, 0); else mac_cursor(k->px, k->w, k->h, k->hx, k->hy); }
u32 set_cursor(u32 h) { u32 o = curh; if (h != curh) { curh = h; show_cur(); } return o; }
static bool dib_cur(const u8 *d, size_t n, Cur *k) {        // BITMAPINFOHEADER with colour and mask
    if (n < 40) return false;
    int w = *(i32 *)(d + 4), h = *(i32 *)(d + 8) / 2, bpp = *(u16 *)(d + 14); u32 used = *(u32 *)(d + 32);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return false;
    int nc = bpp <= 8 ? used ? used : 1 << bpp : 0, st = (w * bpp + 31) / 32 * 4, ms = (w + 31) / 32 * 4;
    const u8 *pal = d + *(u32 *)d, *x = pal + 4 * nc, *m = x + st * h;
    if (x + st * h > d + n) return false;
    bool mask = m + ms * h <= d + n, al = false;
    k->w = w; k->h = h; k->px = calloc(w * h, 4);
    for (int y = 0; y < h; y++) for (int i = 0; i < w; i++) {
        const u8 *r = x + st * (h - 1 - y); u8 *o = k->px + 4 * (y * w + i); u8 b[4] = {0, 0, 0, 255};
        if (bpp == 32) { memcpy(b, r + 4 * i, 4); if (b[3]) al = true; } else if (bpp == 24) memcpy(b, r + 3 * i, 3);
        else if (bpp <= 8) { int v = bpp == 8 ? r[i] : bpp == 4 ? r[i / 2] >> (i & 1 ? 0 : 4) & 15 : r[i / 8] >> (7 - (i & 7)) & 1; memcpy(b, pal + 4 * v, 3); }
        o[0] = b[2]; o[1] = b[1]; o[2] = b[0]; o[3] = b[3];
    }
    if (!al) for (int y = 0; y < h; y++) for (int i = 0; i < w; i++) k->px[4 * (y * w + i) + 3] = mask && m[ms * (h - 1 - y) + i / 8] >> (7 - (i & 7)) & 1 ? 0 : 255;
    return true;
}
static u32 file_cur(const u8 *d, size_t n) {                // .cur, or the first frame of an .ani
    if (n > 12 && !memcmp(d, "RIFF", 4)) {
        for (size_t p = 12; p + 8 < n;) { u32 l = *(u32 *)(d + p + 4); if (!memcmp(d + p, "LIST", 4) && !memcmp(d + p + 8, "fram", 4)) { p += 12; continue; } if (!memcmp(d + p, "icon", 4)) return file_cur(d + p + 8, l); p += 8 + ((l + 1) & ~1u); }
        return 0;
    }
    if (n < 22 || *(u16 *)(d + 4) == 0) return 0;
    u32 off = *(u32 *)(d + 18), len = *(u32 *)(d + 14); Cur k = {0};
    if (off + (size_t)len > n || !dib_cur(d + off, len, &k)) return 0;
    k.hx = *(u16 *)(d + 10); k.hy = *(u16 *)(d + 12);
    return add_cur(k);
}
static u8 *readall(u32 name, size_t *n) { char t[1024], h[1200]; FILE *f = fopen(host_path(utf8_a(S(name), t, sizeof t), h, sizeof h), "rb"); if (!f) return NULL; fseek(f, 0, 2); *n = ftell(f); rewind(f); u8 *d = malloc(*n + 1); fread(d, 1, *n, f); fclose(f); return d; }
static u32 res_cur(u32 mod, u32 name, bool icon) {
    u32 e = res_find(mod, icon ? 14 : 12, name, NULL); Module *m = module_at(e); if (!e) return 0;
    u32 g = m->base + r32(e), n, id = r16(g + 6 + 12), i = res_find(mod, icon ? 3 : 1, id, &n); if (!i) return 0;
    const u8 *d = P(m->base + r32(i)); Cur k = {0};
    if (!icon) { k.hx = *(u16 *)d; k.hy = *(u16 *)(d + 2); d += 4; n -= 4; }
    return dib_cur(d, n, &k) ? add_cur(k) : 0;
}
API(user32, LoadCursorA, 2) { static struct { u32 n, h; } seen[64]; static int ns; if (!a[0]) return 0x1f000 + a[1] % 0x1000; for (int k = 0; k < ns; k++) if (seen[k].n == a[1]) return seen[k].h; u32 h = res_cur(a[0], a[1], false); if (ns < 64) { seen[ns].n = a[1]; seen[ns++].h = h; } return h; }
API(user32, LoadIconA, 2) { return a[0] ? res_cur(a[0], a[1], true) : 0x1f000; }
API(user32, LoadCursorFromFileA, 1) { size_t n; u8 *d = readall(a[0], &n); u32 h = d ? file_cur(d, n) : 0; if (!h) { logf_("[cursor] cannot use %s", S(a[0])); set_error(c, 2); } free(d); return h; }
static u32 load_bmp(const u8 *d, size_t n) {                 // from BITMAPINFOHEADER on
    if (n < 40) return 0;
    return gdi_from_dib(d, d + *(u32 *)d + 4 * (*(u16 *)(d + 14) <= 8 ? *(u32 *)(d + 32) ? *(u32 *)(d + 32) : 1u << *(u16 *)(d + 14) : 0));
}
API(user32, LoadBitmapA, 2) { u32 n, e = res_find(a[0], 2, a[1], &n); return e ? load_bmp(P(module_at(e)->base + r32(e)), n) : 0; }
API(user32, LoadImageA, 6) {
    if (!(a[5] & 0x10)) return a[2] == 0 ? user32_LoadBitmapA(c, a) : res_cur(a[0], a[1], a[2] == 1);
    size_t n; u8 *d = readall(a[1], &n); if (!d) { set_error(c, 2); return 0; }
    u32 h = a[2] == 0 ? n > 54 ? load_bmp(d + 14, n - 14) : 0 : file_cur(d, n); free(d); return h;
}
API(user32, SetCursor, 1) { return set_cursor(a[0]); }
API(user32, GetCursor, 0) { return curh; }
API(user32, ShowCursor, 1) { shown += a[0] ? 1 : -1; show_cur(); return shown; }
API(user32, DestroyCursor, 1) { return 1; }
API(user32, DestroyIcon, 1) { return 1; }
API(user32, CopyIcon, 1) { return a[0]; }
API(user32, DrawIconEx, 9) { return 1; }
API(user32, GetIconInfo, 2) { Cur *k = cur_(a[0]); if (!k) return 0; w32(a[1], 0); w32(a[1] + 4, k->hx); w32(a[1] + 8, k->hy); w32(a[1] + 12, gdi_new_bitmap(k->w, k->h, 1, NULL)); w32(a[1] + 16, gdi_new_bitmap(k->w, k->h, 32, k->px)); return 1; }
API(user32, CreateIconIndirect, 1) {
    u32 p = a[0]; Bitmap *b = gdi_bitmap(r32(p + 16) ? r32(p + 16) : r32(p + 12)), *m = gdi_bitmap(r32(p + 12)); if (!b) return 0;
    Cur k = {b->w, b->h, r32(p + 4), r32(p + 8), calloc(b->w * b->h, 4)}; bool al = false;
    for (int y = 0; y < b->h; y++) for (int x = 0; x < b->w; x++) { u32 v = gdi_get(b, x, y); u8 *o = k.px + 4 * (y * b->w + x); o[0] = v >> 16; o[1] = v >> 8; o[2] = v; o[3] = b->bpp == 32 ? v >> 24 : 0; al |= o[3] != 0; }
    if (!al) for (int y = 0; y < b->h; y++) for (int x = 0; x < b->w; x++) k.px[4 * (y * b->w + x) + 3] = m && x < m->w && y < m->h && gdi_get(m, x, y) & 0xffffff ? 0 : 255;
    return add_cur(k);
}

// ---------------------------------------------------------------- clipboard (text)
static u32 clip_seq = 1;
API(user32, OpenClipboard, 1) { return 1; }
API(user32, CloseClipboard, 0) { return 1; }
API(user32, EmptyClipboard, 0) { return 1; }
API(user32, SetClipboardData, 2) { char *t = NULL; if (a[0] == 1) { size_t n = 3 * strlen(S(a[1])) + 1; t = malloc(n); utf8_a(S(a[1]), t, n); } else if (a[0] == 13) { size_t n = 3 * wlen(P(a[1])) + 1; t = malloc(n); utf8_w(P(a[1]), t, n); } if (t) { mac_clip_set(t); free(t); clip_seq++; } return a[1]; }
API(user32, GetClipboardData, 1) { char *s = a[0] == 1 || a[0] == 13 ? mac_clip_get() : NULL; if (!s) return 0; u32 n = (u32)strlen(s) + 1, r = galloc(2 * n); if (a[0] == 1) put_a(s, S(r), n); else put_w(s, P(r), n); free(s); return r; }
API(user32, IsClipboardFormatAvailable, 1) { return a[0] == 1 || a[0] == 13; }
API(user32, EnumClipboardFormats, 1) { return a[0] == 0 ? 13 : a[0] == 13 ? 1 : 0; }
API(user32, GetClipboardFormatNameA, 3) { return 0; }
API(user32, GetClipboardSequenceNumber, 0) { return clip_seq; }

// ---------------------------------------------------------------- dialogs: the procedure runs, nothing is drawn
static u32 dlg(u32 proc, u32 param, u32 parent) { Win *w; u32 h = new_win(&w); w->dialog = true; w->dlgproc = proc; w->proc = proc; w->parent = parent; w->w = 400; w->h = 300; logf_("[dialog] %08x with procedure %s", h, where(proc)); guest_call(proc, 4, h, 0x110, 0, param); return h; }
API(user32, CreateDialogParamA, 5) { return dlg(a[3], a[4], a[2]); }
API(user32, DialogBoxIndirectParamA, 5) { u32 h = dlg(a[3], a[4], a[2]); Win *w = win(h); w->visible = true; activate(h); u32 m = galloc(28); for (int k = 0; w->used && !w->ended && k < 200; k++) if (take_msg(m, h, 0, 0, true)) send(h, r32(m + 4), r32(m + 8), r32(m + 12)); else UNLOCKED(usleep(5000)); gfree(m); u32 r = w->result; w->used = false; if (active == h) { active = 0; activate(mainw); } return r; }
API(user32, DialogBoxParamA, 5) { return user32_DialogBoxIndirectParamA(c, a); }
API(user32, EndDialog, 2) { Win *w = win(a[0]); if (w) { w->ended = true; w->result = a[1]; w->visible = false; if (active == a[0]) activate(mainw); } return 1; }
API(user32, GetDlgItem, 2) { for (int k = 1; k < 256; k++) if (wins[k].used && wins[k].parent == a[0] && wins[k].id == a[1]) return HW(k); Win *w; u32 h = new_win(&w); w->parent = a[0]; w->id = a[1]; return h; }
API(user32, SetDlgItemTextA, 3) { u32 v[2] = {user32_GetDlgItem(c, a), a[2]}; return user32_SetWindowTextA(c, v); }
API(user32, SendDlgItemMessageA, 5) { return 0; }
