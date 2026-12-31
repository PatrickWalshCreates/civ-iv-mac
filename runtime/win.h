// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the parts of the Windows layer.
#pragma once
#include "rt.h"
#include <pthread.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { TRUE_ = 1, INVALID = 0xffffffffu, WAIT_TIMEOUT_ = 258, INFINITE_ = 0xffffffffu };
// ---- text: windows-1252, UTF-16, UTF-8
u16 cp_to_u16(u8 c);
u8 u16_to_cp(u16 w, bool *lost);
char *utf8_a(const char *s, char *out, size_t n);          // cp1252 -> UTF-8
char *utf8_w(const u16 *s, char *out, size_t n);
u32 put_a(const char *utf8, char *out, u32 n);              // UTF-8 -> cp1252; the length without 0
u32 put_w(const char *utf8, u16 *out, u32 n);
u32 wlen(const u16 *s);
int wfmt(Ctx *c, char *out, const char *fmt, const u32 *args);   // wsprintfA
// ---- paths
char *host_path(const char *win_utf8, char *out, size_t n); // a Windows path -> the Mac's
char *full_win(const char *win_utf8, char *out, size_t n);  // absolute, normalised
void set_error(Ctx *c, u32 e);
void path_init(const char *cwd);
extern char win_dir[128];                                   // the game's folder as Windows sees it; it also names the folder in My Games
extern char win_exe[512];                                   // the program's own Windows path
// ---- kernel objects
typedef enum { K_FREE, K_FILE, K_EVENT, K_MUTEX, K_SEM, K_THREAD, K_MAP, K_FIND, K_STD, K_NEVER } KType;
typedef struct KObj {
    KType type; int refs;
    int fd; u32 access; char *path;
    bool manual, set;
    u32 owner, count, max;
    u32 start, param, exit, tid; bool done, suspended; int prio;
    pthread_t th; Ctx *ctx;
    char **names; int n, pos; char *dir;
    u32 size, prot;
} KObj;
u32 kobj_new(KType t, KObj **o);
KObj *kobj(u32 h);
u32 wait_objects(Ctx *c, int n, const u32 *h, bool all, u32 ms, bool (*wake)(void));   // wake: something else ends the wait
void kernel_wake(void);
u64 now_ns(void);
u32 ticks(void);
// ---- resources
u32 res_find(u32 module, u32 type, u32 name, u32 *size);
// ---- windows (user32.c) and the Mac side (mac.m)
typedef struct Msg { u32 hwnd, msg, wp, lp, time; int x, y; } Msg;
void post_msg(u32 hwnd, u32 msg, u32 wp, u32 lp);
void msg_input(u32 msg, u32 wp, u32 lp, int x, int y);     // from the Mac's main thread
void set_key(int vk, bool down);
u32 main_window(void);
void win_size(int *w, int *h);
void user_active(bool on);
bool mac_window(int w, int h, const char *title, bool fullscreen);
void mac_title(const char *t);
void mac_show(bool on);
void mac_loading(const char *text);                         // the splash says this
void mac_cursor(const u8 *rgba, int w, int h, int hx, int hy);   // NULL: hidden
void mac_warp(int x, int y);
void mac_screen(int *w, int *h);
extern int size_w, size_h;                                  // the size that the launcher asks for, or 0
void *mac_layer(void);
void show_main(void);
extern volatile bool quit_soon;
bool mac_seen(void);                                         // some of the window shows
void mac_clip_set(const char *utf8);
char *mac_clip_get(void);
void mac_open_url(const char *url);
int mac_message(const char *title, const char *text, u32 type);
void mac_quit(int code);
void restart_with(const char *args);                        // once the program has ended
void *mac_font(const char *face, float px, int weight, bool italic);   // CTFontRef
#ifdef __cplusplus
}
#endif
