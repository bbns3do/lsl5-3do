#ifndef VM_H
#define VM_H
#include "sci.h"

extern u8 *g_heap;
#define HR(a)  ((u16)(g_heap[(u16)(a)] | (g_heap[(u16)((a) + 1)] << 8)))
#define HW(a, v) do { u16 a_ = (u16)(a); u16 v_ = (u16)(v); g_heap[a_] = (u8)v_; g_heap[(u16)(a_ + 1)] = (u8)(v_ >> 8); } while (0)
#define HSTR(a) ((char *)&g_heap[(u16)(a)])

/* selector numbers resolved by name at init */
typedef struct {
    int species, superClass, info, name;
    int x, y, z, view, loop, cel, priority, signal, palette;
    int nsTop, nsLeft, nsBottom, nsRight;
    int lsTop, lsLeft, lsBottom, lsRight;
    int brTop, brLeft, brBottom, brRight;
    int underBits, illegalBits, xStep, yStep, heading, cycleSpeed, moveSpeed;
    int doit, del, dispose, init, play, handleEvent, cue;
    int type, message, modifiers, claimed;
    int number, vol, loopSel, handle, min, sec, frame, dataInc, nodePtr, flags;
    int client, dx, dy, b_moveCnt, b_i1, b_i2, b_di, b_xAxis, b_incr, xLast, yLast, completed;
    int mover, looper, cycler, text, font, size, mode, state, value, max, cursor, key;
    int top, left, bottom, right, lsl, elements, mark, back, color, style;
    int moveDone, motionCue, scaleSignal, scaleX, scaleY, maxScale, vanishingY, vanishingX;
    int points, edgeHit, setMotion, setCycle, prevSignal, data, curEvent, lastEvent;
    int skip, parseLang, printLang, subtitleLang;
    int replay, restore;
    int topValue, bottomValue, helpStr, select, sliderView, minY, maxY, quitGame, setCursor;
} Selectors;
extern Selectors S;

/* heap */
u16  heap_alloc(u16 size);
void heap_free(u16 addr);
u16  heap_free_total(void);
u16  heap_largest(void);

/* vm */
void vm_init(void);
void vm_run_game(void);
int  vm_is_object(u16 a);
int  vm_find_selector(const char *name);
const char *vm_selector_name(int sel);
int  vm_prop_index(u16 obj, int sel);
u16  vm_get_prop(u16 obj, int sel);
void vm_set_prop(u16 obj, int sel, u16 v);
int  vm_responds(u16 obj, int sel);
u16  vm_invoke(u16 obj, int sel, int argc, const u16 *args);
u16  vm_send0(u16 obj, int sel);
u16  vm_send1(u16 obj, int sel, u16 a);
u16  vm_class(int n);
u16  vm_script_export(int script, int idx);
void vm_dispose_script(int n);
u16  vm_clone(u16 obj);
void vm_dispose_clone(u16 obj);
const char *vm_obj_name(u16 obj);
void vm_backtrace(void);
u16  vm_globals(void);
u16  vm_script_locals(int num, u16 *nlocals);
extern int g_vmTrace;
extern int g_restarting;
extern int g_gameRestarting;
void vm_request_restart(void);
/* save/restore: snapshot of scripts + heap (compressed); restore longjmps
   into the game's replay method and never returns */
u16  vm_call_export(int scr, int idx, int argc, const u16 *args);
u32  vm_snapshot(u8 *out, u32 max);
int  vm_snapshot_valid(const u8 *data, u32 len);
void vm_restore_snapshot(const u8 *data, u32 len);
u32  zrle_encode(const u8 *in, u32 n, u8 *out, u32 max);
u32  zrle_decode(const u8 *in, u32 n, u8 *out, u32 max);

/* kernel */
typedef u16 (*KernelFn)(int argc, u16 *argv);
u16 kernel_call(int n, int argc, u16 *argv);
void kernel_init(void);
const char *kernel_name(int n);

/* sound (sound.c) */
void snd_init(void);
u16  k_DoSound(int argc, u16 *argv);
void snd_tick(void);
u32  snd_save(u8 *out, u32 max);
void snd_restore(const u8 *d, u32 len);
const u8 *vfs_get(const char *name, u32 *len);
int  vfs_put(const char *name, const u8 *d, u32 len);
void prefs_load(void);
int  save_describe(const char *fname, char *out, int max);
void save_forget(const char *fname);
void prefs_save_if_changed(void);
int  snd_get_master(void);
void snd_set_master(int v);
void vfs_delete(const char *name);
void kernel_after_restore(void);
void kernel_flush_events(void);
extern int g_freezeAnimate;
void gfx_restore_reset(void);
#endif
