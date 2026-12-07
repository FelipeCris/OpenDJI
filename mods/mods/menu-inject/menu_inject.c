/*
 * mod_menu_inject — native "ODJI" row in the stock left sidebar
 * (N3 fw 0900, Goggles 3 fw 01.00.1400 / 01.00.1600).
 *
 * Original code (MIT). Slot map (same on every supported build):
 *
 *   MxBindableAbstractMenu slots: 55 Reload, 57 Dismiss, 60 Postreload
 *   data source (menu object + 73*8): 11 Size, 12 At
 *
 * N3 0900: the slot map and the EW object-vtable GOT offsets
 * (libew_gls.so base + 0x6316bf0 main, +0x6319460 more) are documented facts
 * from the E420Z N3 app's UI-SDK/UI-INTERNALS docs (MIT project;
 * natartos-derived parts are AGPL — no code is copied here).
 *
 * Goggles 3 1400/1600: static RE of the stock libew_gls.so (see
 * findings/mods-and-ui/g3-menu-inject.md). The class tables are exported
 * symbols (__vmt_DuThemedControlsMainMenu, ...); the mod resolves them by
 * name and then verifies every resolved address, the GNU build ID and the
 * three original slot values against a per-build table before patching.
 * Any mismatch disables the mod for the session (fail closed).
 *
 * The mod is opt-in: create /data/local/tmp/odji/menu-inject-on and restart
 * the UI. It gives the menu's data source its own vtable copy; on G3 the only
 * shared table it writes is the DuThemedControlsMainMenu class table
 * (slots 55/57), never the MxBindableAbstractMenu base table.
 *
 * Safety: build-gated by ro.build.version.incremental (+ ro.product.device on
 * G3), no /system writes, no frame suppression, no input hooks. The action
 * only writes a small command file under /data/local/tmp/odji/.
 *
 * Entry points:
 *   odji_mod_entry()                 — odji-mods loader (bionic)
 *   natartos_mod_init(loader_dlsym)  — E420Z/n3mods.so loader (freestanding)
 *
 * Build with -DODJI_LOADER for the odji entry (imports dlsym); without it the
 * mod has no direct libc imports and uses the passed resolver.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>

#ifdef ODJI_LOADER
#include <dlfcn.h>
#endif

#include "../../api.h"

/* ---- raw syscalls (works under both loaders) --------------------------- */

#define __NR_openat     56
#define __NR_read       63
#define __NR_write      64
#define __NR_close      57
#define __NR_mprotect   226
#define __NR_nanosleep  101
#define __NR_mkdirat    34

#define AT_FDCWD        (-100)
#define O_RDONLY        0
#define O_WRONLY        1
#define O_CREAT         0100
#define O_APPEND        02000
#define O_TRUNC         01000
#define PROT_READ       1
#define PROT_WRITE      2

#if defined(__aarch64__)
static long sys_openat(int dirfd, const char *path, int flags, int mode)
{
    register long x0 __asm__("x0") = dirfd;
    register long x1 __asm__("x1") = (long)path;
    register long x2 __asm__("x2") = flags;
    register long x3 __asm__("x3") = mode;
    register long x8 __asm__("x8") = __NR_openat;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}

static long sys_read(int fd, void *buf, long n)
{
    register long x0 __asm__("x0") = fd;
    register long x1 __asm__("x1") = (long)buf;
    register long x2 __asm__("x2") = n;
    register long x8 __asm__("x8") = __NR_read;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static long sys_write(int fd, const void *buf, long n)
{
    register long x0 __asm__("x0") = fd;
    register long x1 __asm__("x1") = (long)buf;
    register long x2 __asm__("x2") = n;
    register long x8 __asm__("x8") = __NR_write;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static long sys_close(int fd)
{
    register long x0 __asm__("x0") = fd;
    register long x8 __asm__("x8") = __NR_close;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static long sys_mprotect(void *addr, long len, int prot)
{
    register long x0 __asm__("x0") = (long)addr;
    register long x1 __asm__("x1") = len;
    register long x2 __asm__("x2") = prot;
    register long x8 __asm__("x8") = __NR_mprotect;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static void sys_sleep_ms(int ms)
{
    long ts[2] = { ms / 1000, (ms % 1000) * 1000000L };
    register long x0 __asm__("x0") = (long)ts;
    register long x1 __asm__("x1") = 0;
    register long x8 __asm__("x8") = __NR_nanosleep;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x8) : "memory");
}

static void sys_mkdir(const char *path)
{
    register long x0 __asm__("x0") = AT_FDCWD;
    register long x1 __asm__("x1") = (long)path;
    register long x2 __asm__("x2") = 0755;
    register long x8 __asm__("x8") = __NR_mkdirat;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
}

#else
static long sys_openat(int d,const char *p,int f,int m){(void)d;(void)p;(void)f;(void)m;return -1;}
static long sys_read(int f,void *b,long n){(void)f;(void)b;(void)n;return -1;}
static long sys_write(int f,const void *b,long n){(void)f;(void)b;(void)n;return -1;}
static long sys_close(int f){(void)f;return -1;}
static long sys_mprotect(void *a,long l,int p){(void)a;(void)l;(void)p;return -1;}
static void sys_sleep_ms(int ms){(void)ms;}
static void sys_mkdir(const char *p){(void)p;}
#endif

/* ---- tiny string/memory helpers (no libc) ------------------------------ */

static int s_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static void m_copy(void *dst, const void *src, long n)
{
    char *d = (char *)dst;
    const char *s = (const char *)src;
    while (n-- > 0) *d++ = *s++;
}

static void m_zero(void *dst, long n)
{
    char *d = (char *)dst;
    while (n-- > 0) *d++ = 0;
}


static int s_contains(const char *hay, const char *needle)
{
    for (int i = 0; hay[i]; i++) {
        int j = 0;
        while (needle[j] && hay[i + j] == needle[j]) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

static int s_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* ---- logging / command files ------------------------------------------ */

#define STATE_DIR  "/data/local/tmp/odji"
#define LOG_PATH   STATE_DIR "/menu-inject.log"
#define FLAG_PATH  STATE_DIR "/menu-inject-on"
#define CMD_PATH   STATE_DIR "/menu.cmd"

static void log_line2(const char *msg, const char *val)
{
    int fd = (int)sys_openat(AT_FDCWD, LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    sys_write(fd, "[menu-inject] ", 14);
    sys_write(fd, msg, s_len(msg));
    if (val) sys_write(fd, val, s_len(val));
    sys_write(fd, "\n", 1);
    sys_close(fd);
}

static void log_line(const char *msg) { log_line2(msg, 0); }

static void log_kv(const char *k, unsigned long v)
{
    char buf[96];
    int i = 0;
    while (*k && i < 40) buf[i++] = *k++;
    buf[i++] = '0'; buf[i++] = 'x';
    int started = 0;
    for (int j = 60; j >= 0; j -= 4) {
        int n = (int)((v >> j) & 0xf);
        if (!started && n == 0 && j > 0) continue;
        started = 1;
        buf[i++] = (char)(n < 10 ? '0' + n : 'a' + n - 10);
    }
    if (!started) buf[i++] = '0';
    buf[i] = 0;
    log_line(buf);
}

static int file_exists(const char *path)
{
    int fd = (int)sys_openat(AT_FDCWD, path, O_RDONLY, 0);
    if (fd < 0) return 0;
    sys_close(fd);
    return 1;
}

static void write_cmd(const char *line)
{
    int fd = (int)sys_openat(AT_FDCWD, CMD_PATH,
                             O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    sys_write(fd, line, s_len(line));
    sys_write(fd, "\n", 1);
    sys_close(fd);
    log_line("action -> menu.cmd");
}

/* ---- EW ABI (identical on N3 0900 and G3 1400/1600 where verified) ------ */

/* Menu object (MxBindableAbstractMenu) virtual slots, 8-byte entries.
 * G3: the virtual dispatchers MxBindableAbstractMenu__Reload/__Dismiss/
 * __Postreload are `ldr x8,[x0]; ldr x1,[x8,#off]; br x1` with
 * off = 440 / 456 / 480 (1400 @0x7998f8/0x780338/0x8ea994,
 * 1600 @0x73d2c8/0x76d7b4/0x76d2a4). */
#define SLOT_RELOAD    55
#define SLOT_DISMISS   57
#define SLOT_POST      60
/* Data source slots: MxBindableAbstractMenuDataSource__Size/__At load
 * +88 / +96 (G3 1400 @0x7164f8/0x716164, 1600 @0x72df3c/0x72dba8). */
#define DS_SIZE        11
#define DS_AT          12
/* menu->DataSource: MxBindableAbstractMenu_Reload `ldr x8,[x19,#584]`,
 * OnSetDataSource `str x20,[x19,#584]` (G3 1600 @0x76cf30/@0x76cd90). */
#define DS_OFFSET      (73 * 8)
/* EW class table: +16 is the ancestor table (EwCastObject in
 * libewrte_gfx_soft.11.00.so @0xff28 walks obj->vmt, then vmt[+16]). */
#define EW_VMT_ANCESTOR 2

/* MxBindableMenuItemData (G3: 152-byte instance; CreateCopy @0x76fd6c
 * 1600 copies exactly these fields). Indices are 8-byte words. */
#define ITEM_VALUE     4    /* +32  value object (action)                */
#define ITEM_ICON      5    /* +40                                       */
#define ITEM_TITLE     16   /* +128 XString title                        */
#define ITEM_SUBTITLE  17   /* +136 XString subtitle                     */
/* MxBindableMenuItemActionValue (G3: 48-byte instance): +32/+40 is the
 * XSlot {object, method} (OnSetAction @0x770034 1600: stp x21,x19,[x20,#32]). */
#define ACT_SLOT_OBJ   4
#define ACT_SLOT_FN    5

_Static_assert(SLOT_RELOAD * 8 == 440, "Reload slot offset (G3 dispatcher)");
_Static_assert(SLOT_DISMISS * 8 == 456, "Dismiss slot offset (G3 dispatcher)");
_Static_assert(SLOT_POST * 8 == 480, "Postreload slot offset (G3 dispatcher)");
_Static_assert(DS_SIZE * 8 == 88 && DS_AT * 8 == 96, "data source slots");
_Static_assert(DS_OFFSET == 584, "menu->DataSource offset");
_Static_assert(EW_VMT_ANCESTOR * 8 == 16, "EW class ancestor offset");
_Static_assert(ITEM_VALUE * 8 == 32 && ITEM_ICON * 8 == 40, "item value/icon");
_Static_assert(ITEM_TITLE * 8 == 128 && ITEM_SUBTITLE * 8 == 136, "item strings");
_Static_assert(ACT_SLOT_OBJ * 8 == 32 && ACT_SLOT_FN * 8 == 40, "action slot");

#define G3_ITEM_SIZE    152
#define G3_ACTION_SIZE  48

/* ---- per-firmware targets ---------------------------------------------- */

#define MI_LOOKUP_GOT     1   /* N3: object-vtable pointers in libew_gls GOT  */
#define MI_LOOKUP_SYMBOL  2   /* G3: exported __vmt_* symbols, verified below */

struct mi_target {
    const char *name;
    const char *device;        /* ro.product.device; 0 = not checked       */
    const char *incremental;   /* ro.build.version.incremental             */
    /* N3: upstream gate, a plain substring search of build.prop. */
    const char *legacy_needle;
    int lookup;
    /* strict (G3): exact clone sizes, typed template row, row clone as the
     * slot object, no CoreVerticalList rebuild after Reload, main menu only. */
    int strict;
    /* MI_LOOKUP_GOT: offsets from the dladdr() base of libew_gls.so. */
    unsigned long got_main, got_more;
    /* MI_LOOKUP_SYMBOL: link-time addresses in the stock libew_gls.so. */
    unsigned long reload_va;      /* MxBindableAbstractMenu_Reload         */
    unsigned long dismiss_va;     /* MxBindableAbstractMenu_Dismiss        */
    unsigned long postreload_va;  /* MxBindableMenu_Postreload             */
    unsigned long vmt_main_va;    /* __vmt_DuThemedControlsMainMenu        */
    unsigned long vmt_item_va;    /* __vmt_MxBindableMenuItemData          */
    unsigned long vmt_action_va;  /* __vmt_MxBindableMenuItemActionValue   */
    unsigned long build_id_va;    /* NT_GNU_BUILD_ID descriptor (16 bytes) */
    unsigned char build_id[16];
    int item_size, action_size;   /* bytes cloned from the template row    */
};

static const struct mi_target MI_TARGETS[] = {
    {
        .name = "N3 01.00.0900", .device = 0, .incremental = "29024",
        .legacy_needle = "ro.build.version.incremental=29024",
        .lookup = MI_LOOKUP_GOT, .strict = 0,
        .got_main = 0x6316bf0UL, .got_more = 0x6319460UL,
        .item_size = 256, .action_size = 64,
    },
    {
        /* libew_gls.so sha256 47f03ef4cc7ad310..., system_recon.img of the
         * 01.00.1400 OTA. */
        .name = "G3 01.00.1400", .device = "e3t_zv902", .incremental = "32055",
        .lookup = MI_LOOKUP_SYMBOL, .strict = 1,
        .reload_va = 0x8ea638UL, .dismiss_va = 0x8eac98UL,
        .postreload_va = 0x8ec584UL, .vmt_main_va = 0x69cd660UL,
        .vmt_item_va = 0x69e1c18UL, .vmt_action_va = 0x69e1df8UL,
        .build_id_va = 0x213228UL,
        .build_id = { 0x3d, 0x91, 0x06, 0x5c, 0xf9, 0xe5, 0x30, 0x7d,
                      0x5c, 0x4b, 0xce, 0x6e, 0x5f, 0xd3, 0x13, 0xac },
        .item_size = G3_ITEM_SIZE, .action_size = G3_ACTION_SIZE,
    },
    {
        /* libew_gls.so sha256 3021cebd64993711..., /system of a 01.00.1600
         * unit. */
        .name = "G3 01.00.1600", .device = "e3t_zv902", .incremental = "38460",
        .lookup = MI_LOOKUP_SYMBOL, .strict = 1,
        .reload_va = 0x76cf30UL, .dismiss_va = 0x76d5b4UL,
        .postreload_va = 0x76eeacUL, .vmt_main_va = 0x6c2d7f0UL,
        .vmt_item_va = 0x6b3fd00UL, .vmt_action_va = 0x6b3fee0UL,
        .build_id_va = 0x218228UL,
        .build_id = { 0x54, 0x32, 0x3d, 0xa7, 0x52, 0x60, 0x04, 0xb9,
                      0xe5, 0xc3, 0xd7, 0x5d, 0x17, 0x25, 0x39, 0xe5 },
        .item_size = G3_ITEM_SIZE, .action_size = G3_ACTION_SIZE,
    },
};
#define MI_NTARGETS ((int)(sizeof MI_TARGETS / sizeof MI_TARGETS[0]))

static const struct mi_target *g_target;

/* ---- build gate -------------------------------------------------------- */

/* Copy the value of an exact "key=value" line of a build.prop text. */
static int prop_value(const char *buf, const char *key, char *out, int outsz)
{
    int klen = s_len(key);
    const char *p = buf;
    while (*p) {
        int i = 0;
        while (i < klen && p[i] == key[i]) i++;
        if (i == klen && p[i] == '=') {
            const char *v = p + klen + 1;
            int n = 0;
            while (v[n] && v[n] != '\n' && v[n] != '\r' && n < outsz - 1) {
                out[n] = v[n];
                n++;
            }
            out[n] = 0;
            return 1;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 0;
}

static const struct mi_target *mi_select_target(const char *buildprop)
{
    char inc[32], dev[64];
    /* N3: same check as upstream c140dbf. */
    for (int i = 0; i < MI_NTARGETS; i++)
        if (MI_TARGETS[i].legacy_needle &&
            s_contains(buildprop, MI_TARGETS[i].legacy_needle))
            return &MI_TARGETS[i];
    /* G3: exact "key=value" lines. */
    if (!prop_value(buildprop, "ro.build.version.incremental", inc, sizeof inc))
        return 0;
    int has_dev = prop_value(buildprop, "ro.product.device", dev, sizeof dev);
    for (int i = 0; i < MI_NTARGETS; i++) {
        const struct mi_target *t = &MI_TARGETS[i];
        if (t->legacy_needle || !s_eq(inc, t->incremental)) continue;
        if (t->device && (!has_dev || !s_eq(dev, t->device))) continue;
        return t;
    }
    return 0;
}

static const struct mi_target *supported_build(void)
{
    char buf[8192];
    int fd = (int)sys_openat(AT_FDCWD, "/system/build.prop", O_RDONLY, 0);
    if (fd < 0) return 0;
    long n = sys_read(fd, buf, sizeof buf - 1);
    sys_close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    const struct mi_target *t = mi_select_target(buf);
    if (!t) {
        char inc[32];
        if (prop_value(buf, "ro.build.version.incremental", inc, sizeof inc))
            log_line2("unknown incremental=", inc);
    }
    return t;
}

/* ---- resolver / EW symbols -------------------------------------------- */

typedef void  (*fn_voidp)(void *);
typedef void *(*fn_newstr)(const char *);
typedef int   (*fn_size)(void *);
typedef void *(*fn_at)(void *, int);
typedef int   (*fn_setnoi)(void *, int);
typedef int   (*fn_pcreate)(unsigned long *, const void *, void *(*)(void *), void *);
typedef int   (*fn_dladdr)(const void *, void *);

static void *(*g_resolve)(void *handle, const char *name);
static fn_voidp g_orig_reload;
static fn_voidp g_orig_dismiss;
static fn_newstr g_new_str;
static fn_setnoi g_set_noi;
static fn_pcreate g_pthread_create;
static fn_dladdr g_dladdr;

static void *g_ew_base;
static void *g_main_vmt;
static void *g_more_vmt;
static void *g_vmt_item;     /* G3: __vmt_MxBindableMenuItemData        */
static void *g_vmt_action;   /* G3: __vmt_MxBindableMenuItemActionValue */
static int g_ew_ready;
static int g_patched_main;
static int g_patched_more;

static unsigned char g_item[256] __attribute__((aligned(8)));
static unsigned char g_act[64] __attribute__((aligned(8)));
static int g_item_ready;
static int g_action_id;

_Static_assert(G3_ITEM_SIZE <= (int)sizeof g_item, "item clone buffer");
_Static_assert(G3_ACTION_SIZE <= (int)sizeof g_act, "action clone buffer");

/* Resolved G3 symbols, checked against the target table before any write. */
struct mi_syms {
    void *reload, *dismiss, *postreload;
    void *vmt_main, *vmt_item, *vmt_action;
};

/* All resolved addresses must share one load bias with the table. */
static int mi_check_symbols(const struct mi_target *t, const struct mi_syms *s,
                            unsigned long *bias_out)
{
    unsigned long bias = (unsigned long)s->reload - t->reload_va;
    if ((unsigned long)s->dismiss != bias + t->dismiss_va) return 0;
    if ((unsigned long)s->postreload != bias + t->postreload_va) return 0;
    if ((unsigned long)s->vmt_main != bias + t->vmt_main_va) return 0;
    if ((unsigned long)s->vmt_item != bias + t->vmt_item_va) return 0;
    if ((unsigned long)s->vmt_action != bias + t->vmt_action_va) return 0;
    *bias_out = bias;
    return 1;
}

static int mi_check_build_id(const struct mi_target *t, const unsigned char *id)
{
    for (int i = 0; i < 16; i++)
        if (id[i] != t->build_id[i]) return 0;
    return 1;
}

/* The stock slot values (relocated by the dynamic linker) must be intact. */
static int mi_check_slots(const struct mi_syms *s)
{
    void **v = (void **)s->vmt_main;
    return v[SLOT_RELOAD] == s->reload && v[SLOT_DISMISS] == s->dismiss &&
           v[SLOT_POST] == s->postreload;
}

/* ---- vtable helpers ---------------------------------------------------- */

static int patch_slot(void **v, int slot, void *new_fn, void **out_orig)
{
    void *cur = v[slot];
    if (!cur || cur == new_fn) return cur == new_fn;
    *out_orig = cur;
    unsigned long page = (unsigned long)&v[slot] & ~4095UL;
    if (sys_mprotect((void *)page, 8192, PROT_READ | PROT_WRITE) < 0)
        return 0;
    v[slot] = new_fn;
    sys_mprotect((void *)page, 8192, PROT_READ);
    return 1;
}

static int ew_is_a(const void *obj, const void *cls)
{
    if (!obj || !cls) return 0;
    void *const *v = *(void *const *const *)obj;
    for (int depth = 0; v && depth < 16; depth++) {
        if (v == cls) return 1;
        v = (void *const *)v[EW_VMT_ANCESTOR];
    }
    return 0;
}

/* ======================================================================
 * N3 0900 path — kept textually identical to upstream c140dbf (no N3
 * device or binary was available to re-verify it; see
 * findings/mods-and-ui/g3-menu-inject.md "Notes for N3 maintainers").
 * ==================================================================== */

static void *g_ds;
static void *g_ds_vmt[32];
static fn_size g_orig_size;
static fn_at g_orig_at;
static int g_wrapped;

static int patch_ds(void *ds)
{
    if (!ds) return 0;
    void **v = *(void ***)ds;
    if (!v) return 0;
    if (v[DS_SIZE] == (void *)0) return 0;

    g_orig_size = (fn_size)v[DS_SIZE];
    g_orig_at = (fn_at)v[DS_AT];
    if (!g_orig_size || !g_orig_at) return 0;

    for (int i = 0; i < 32; i++) g_ds_vmt[i] = v[i];
    g_ds_vmt[DS_SIZE] = (void *)0; /* set below after wrap functions exist */
    g_ds_vmt[DS_AT] = (void *)0;
    g_ds = ds;
    return 1;
}

/* ---- data-source wrapper ---------------------------------------------- */

static int wrap_size(void *ds)
{
    if (!g_orig_size) return 0;
    if (ds == g_ds) return g_orig_size(ds) + 1;
    return g_orig_size(ds);
}

static void *wrap_at(void *ds, int index)
{
    if (!g_orig_at) return 0;
    if (ds == g_ds) {
        if (index == 0) return g_item_ready ? g_item : g_orig_at(ds, 0);
        return g_orig_at(ds, index - 1);
    }
    return g_orig_at(ds, index);
}

static void install_wrap(void *ds)
{
    g_ds_vmt[DS_SIZE] = (void *)wrap_size;
    g_ds_vmt[DS_AT] = (void *)wrap_at;
    *(void ***)ds = g_ds_vmt;   /* the data-source object itself is writable */
    g_wrapped = 1;
    log_line("data source wrapped");
}

/* ---- item construction ------------------------------------------------- */

/* The single ODJI row cycles through the host action hub commands. The host
 * daemon (mods/host/menu_actions.py) executes each and consumes the file. */
static const char *const MENU_CYCLE[] = {"analog", "open", "capture", "status", "close"};
static int g_cycle;

static const char *menu_next_cmd(int *idx)
{
    int n = (int)(sizeof MENU_CYCLE / sizeof MENU_CYCLE[0]);
    if (*idx < 0) *idx = 0;
    const char *c = MENU_CYCLE[*idx % n];
    *idx = (*idx + 1) % n;
    return c;
}

static void menu_action(void *obj)
{
    (void)obj;
    write_cmd(menu_next_cmd(&g_cycle));
}

static int prepare_item(void *ds)
{
    if (!g_new_str || !g_orig_size || !g_orig_at) return 0;
    int n = g_orig_size(ds);
    if (n < 1) return 0;
    /* Use the first (always-enabled) stock row as the item template, as the
     * E420Z menuinject does; the Settings row is only an icon source. */
    int ti = 0;
    void *tmpl = g_orig_at(ds, ti);
    if (!tmpl) return 0;

    unsigned long *tp = (unsigned long *)tmpl;

    /* 64-byte action clone; [4]=object, [5]=method. */
    if (tp[4]) m_copy(g_act, (void *)tp[4], sizeof g_act);
    else m_zero(g_act, sizeof g_act);
    ((unsigned long *)g_act)[4] = (unsigned long)&g_action_id;
    ((unsigned long *)g_act)[5] = (unsigned long)menu_action;

    /* 256-byte item clone; [4]=action, [5]=icon, [16]=title, [17]=subtitle. */
    m_copy(g_item, tmpl, sizeof g_item);
    unsigned long *d = (unsigned long *)g_item;
    d[4] = (unsigned long)g_act;
    if (tp[5]) d[5] = tp[5];
    void *title = g_new_str("ODJI");
    void *sub = g_new_str("Mods");
    if (!title) return 0;
    d[16] = (unsigned long)title;
    d[17] = sub ? (unsigned long)sub : 0;
    g_item_ready = 1;
    log_line("item ready");
    return 1;
}

/* ---- Reload / Dismiss hooks ------------------------------------------- */

static void hook_reload(void *self)
{
    void *ds = *(void **)((char *)self + DS_OFFSET);
    if (ds) {
        if (!g_wrapped || ds != g_ds) {
            if (patch_ds(ds)) install_wrap(ds);
        }
        if (g_wrapped && ds == g_ds) prepare_item(ds);
    }

    if (g_orig_reload) g_orig_reload(self);

    if (ds && g_wrapped) {
        if (g_set_noi) g_set_noi(self, 0);
        void **v = *(void ***)self;
        if (v && v[SLOT_POST])
            ((fn_voidp)v[SLOT_POST])(self);
    }
}

static void hook_dismiss(void *self)
{
    if (g_orig_dismiss) g_orig_dismiss(self);
}

/* ======================================================================
 * Goggles 3 1400/1600 path ("strict"): separate code, separate state.
 * ==================================================================== */

/* One private vtable copy per data-source class, so two data sources of
 * different classes never share (and mix) original methods. */
#define MI_DS_SLOTS        32
#define MI_MAX_DS_CLASSES  4

struct mi_ds_class {
    void **orig;
    void *copy[MI_DS_SLOTS];
    fn_size size;
    fn_at at;
};

static struct mi_ds_class g_dsc[MI_MAX_DS_CLASSES];
static int g_ndsc;
static void *g_ds_g3;   /* data source that currently gets the ODJI row */

static struct mi_ds_class *ds_class_of(void *ds)
{
    void **v = *(void ***)ds;
    for (int i = 0; i < g_ndsc; i++)
        if (v == g_dsc[i].copy) return &g_dsc[i];
    return 0;
}

/* The extra row is only counted once it has been built. */
static int wrap_size_g3(void *ds)
{
    struct mi_ds_class *c = ds_class_of(ds);
    if (!c) return 0;
    int n = c->size(ds);
    if (ds == g_ds_g3 && g_item_ready) n++;
    return n;
}

static void *wrap_at_g3(void *ds, int index)
{
    struct mi_ds_class *c = ds_class_of(ds);
    if (!c) return 0;
    if (ds == g_ds_g3 && g_item_ready) {
        if (index == 0) return g_item;
        index--;
    }
    return c->at(ds, index);
}

static int wrap_ds_g3(void *ds)
{
    if (!ds) return 0;
    void **v = *(void ***)ds;
    if (!v) return 0;
    if (ds_class_of(ds)) return 1;          /* already wrapped */

    struct mi_ds_class *c = 0;
    for (int i = 0; i < g_ndsc; i++)
        if (g_dsc[i].orig == v) c = &g_dsc[i];
    if (!c) {
        if (g_ndsc >= MI_MAX_DS_CLASSES) {
            log_line("data source class table full; not wrapping");
            return 0;
        }
        if (!v[DS_SIZE] || !v[DS_AT]) return 0;
        c = &g_dsc[g_ndsc];
        for (int i = 0; i < MI_DS_SLOTS; i++) c->copy[i] = v[i];
        c->orig = v;
        c->size = (fn_size)v[DS_SIZE];
        c->at = (fn_at)v[DS_AT];
        c->copy[DS_SIZE] = (void *)wrap_size_g3;
        c->copy[DS_AT] = (void *)wrap_at_g3;
        /* Make the copy a "subclass" of the real class, so
         * EwCastObject(ds, <its own class>) still succeeds. */
        c->copy[EW_VMT_ANCESTOR] = (void *)v;
        g_ndsc++;
    }
    *(void ***)ds = c->copy;   /* the data-source object itself is writable */
    log_line("data source wrapped");
    return 1;
}

/* First stock row that is a MxBindableMenuItemData whose value is a
 * MxBindableMenuItemActionValue. */
static void *find_template_g3(struct mi_ds_class *c, void *ds)
{
    int n = c->size(ds);
    for (int i = 0; i < n && i < 64; i++) {
        void *row = c->at(ds, i);
        if (!ew_is_a(row, g_vmt_item)) continue;
        void *val = (void *)((unsigned long *)row)[ITEM_VALUE];
        if (ew_is_a(val, g_vmt_action)) return row;
    }
    return 0;
}

static int prepare_item_g3(void *ds)
{
    struct mi_ds_class *c = ds_class_of(ds);
    g_item_ready = 0;
    if (!g_new_str || !c || !g_target) return 0;

    void *tmpl = find_template_g3(c, ds);
    if (!tmpl) {
        log_line("no action-row template; row not inserted");
        return 0;
    }

    unsigned long *tp = (unsigned long *)tmpl;
    m_zero(g_act, sizeof g_act);
    m_zero(g_item, sizeof g_item);

    /* Exact clones (152 B row, 48 B action). The slot object must be a
     * well-formed EW object (the GC writes obj+8 while marking), so the row
     * clone is used instead of a bare int. */
    m_copy(g_act, (void *)tp[ITEM_VALUE], g_target->action_size);
    unsigned long *a = (unsigned long *)g_act;
    a[ACT_SLOT_OBJ] = (unsigned long)g_item;
    a[ACT_SLOT_FN] = (unsigned long)menu_action;

    m_copy(g_item, tmpl, g_target->item_size);
    unsigned long *d = (unsigned long *)g_item;
    d[ITEM_VALUE] = (unsigned long)g_act;
    void *title = g_new_str("ODJI");
    void *sub = g_new_str("Mods");
    if (!title) return 0;
    d[ITEM_TITLE] = (unsigned long)title;
    d[ITEM_SUBTITLE] = sub ? (unsigned long)sub : 0;
    g_item_ready = 1;
    log_line("item ready");
    return 1;
}

/* No post-Reload rebuild on G3: the stock Reload already tail-calls
 * Postreload (slot 60), and MxBindableMenu is not a CoreVerticalList, so
 * CoreVerticalList_OnSetNoOfItems(self, 0) would write unrelated fields of
 * the menu object. */
static void hook_reload_g3(void *self)
{
    void *ds = *(void **)((char *)self + DS_OFFSET);
    if (ds && wrap_ds_g3(ds)) {
        g_ds_g3 = ds;
        prepare_item_g3(ds);
    }
    if (g_orig_reload) g_orig_reload(self);
}

static int patch_menu(void *vmt, const char *name, int *patched)
{
    if (!vmt || *patched) return 0;
    void **v = (void **)vmt;
    log_kv(name, (unsigned long)vmt);
    void *hook = (g_target && g_target->strict) ? (void *)hook_reload_g3
                                                : (void *)hook_reload;
    int r = patch_slot(v, SLOT_RELOAD, hook, (void **)&g_orig_reload);
    int d = patch_slot(v, SLOT_DISMISS, (void *)hook_dismiss, (void **)&g_orig_dismiss);
    log_kv("reload=", (unsigned long)r);
    log_kv("dismiss=", (unsigned long)d);
    if (r && d) { *patched = 1; return 1; }
    return 0;
}

/* ---- EW resolution ----------------------------------------------------- */

/* Return 1 = resolved, 0 = not loaded yet (retry), -1 = abort (fail closed).
 * This MUST run late: loaders preload mods before dji_glasses has dlopen()ed
 * libew_gls.so, so the symbols are not visible at init time. */
static int resolve_ew_got(void)
{
    g_new_str = (fn_newstr)g_resolve((void *)0, "EwNewStringAnsi");
    g_set_noi = (fn_setnoi)g_resolve((void *)0, "CoreVerticalList_OnSetNoOfItems");
    void *reload = g_resolve((void *)0, "MxBindableAbstractMenu_Reload");
    if (!g_new_str || !g_set_noi || !reload) return 0;

    /* Dl_info: { const char *fname; void *fbase; const char *sname; void *saddr; } */
    void *info[4] = {0, 0, 0, 0};
    if (!g_dladdr || g_dladdr(reload, info) == 0 || !info[1]) return 0;
    g_ew_base = info[1];
    log_kv("new_str=", (unsigned long)g_new_str);
    log_kv("set_noi=", (unsigned long)g_set_noi);
    log_kv("reload_sym=", (unsigned long)reload);
    log_kv("ew_base=", (unsigned long)g_ew_base);
    return 1;
}

static int resolve_ew_symbols(const struct mi_target *t)
{
    struct mi_syms s;
    s.reload = g_resolve((void *)0, "MxBindableAbstractMenu_Reload");
    s.dismiss = g_resolve((void *)0, "MxBindableAbstractMenu_Dismiss");
    s.postreload = g_resolve((void *)0, "MxBindableMenu_Postreload");
    s.vmt_main = g_resolve((void *)0, "__vmt_DuThemedControlsMainMenu");
    s.vmt_item = g_resolve((void *)0, "__vmt_MxBindableMenuItemData");
    s.vmt_action = g_resolve((void *)0, "__vmt_MxBindableMenuItemActionValue");
    fn_newstr new_str = (fn_newstr)g_resolve((void *)0, "EwNewStringAnsi");
    if (!s.reload) return 0;   /* libew_gls.so not loaded yet */
    if (!s.dismiss || !s.postreload || !s.vmt_main || !s.vmt_item ||
        !s.vmt_action || !new_str) {
        log_line("missing EW symbols");
        return -1;
    }

    unsigned long bias = 0;
    if (!mi_check_symbols(t, &s, &bias)) {
        log_line("symbol layout mismatch");
        return -1;
    }
    /* Safe to read: every symbol above matched the table at this bias, so
     * the first PT_LOAD of this exact library is mapped there. */
    if (!mi_check_build_id(t, (const unsigned char *)(bias + t->build_id_va))) {
        log_line("libew_gls.so build id mismatch");
        return -1;
    }
    if (!mi_check_slots(&s)) {
        log_line("main menu slots not stock");
        return -1;
    }
    g_new_str = new_str;
    g_main_vmt = s.vmt_main;
    g_vmt_item = s.vmt_item;
    g_vmt_action = s.vmt_action;
    log_kv("ew_bias=", bias);
    log_kv("main_vmt=", (unsigned long)g_main_vmt);
    return 1;
}

static int resolve_ew(void)
{
    if (!g_resolve || !g_target) return -1;
    if (g_target->lookup == MI_LOOKUP_SYMBOL) return resolve_ew_symbols(g_target);
    return resolve_ew_got();
}

/* ---- late init thread -------------------------------------------------- */

static void refresh_vmts(void)
{
    if (!g_ew_base) return;
    void *m = *(void **)((char *)g_ew_base + g_target->got_main);
    void *o = *(void **)((char *)g_ew_base + g_target->got_more);
    if (m) g_main_vmt = m;
    if (o) g_more_vmt = o;
}

static void *late_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 160; i++) {
        sys_sleep_ms(250);
        if (!g_ew_ready) {
            int r = resolve_ew();
            if (r < 0) {
                log_line("disabled: EW verification failed (fail closed)");
                return 0;
            }
            if (r == 0) continue;
            g_ew_ready = 1;
        }
        if (g_target->lookup == MI_LOOKUP_GOT) refresh_vmts();
        if (g_main_vmt && ((void **)g_main_vmt)[SLOT_RELOAD]) {
            if (patch_menu(g_main_vmt, "main", &g_patched_main) &&
                (g_target->strict || !g_more_vmt ||
                 patch_menu(g_more_vmt, "more", &g_patched_more))) {
                log_line("late vtable patch done");
                return 0;
            }
        }
    }
    log_line("late vtable patch timeout");
    return 0;
}

/* ---- common init ------------------------------------------------------- */

static void common_init(void)
{
    sys_mkdir(STATE_DIR);
    if (!file_exists(FLAG_PATH)) {
        log_line("disabled (no menu-inject-on flag)");
        return;
    }
    g_target = supported_build();
    if (!g_target) {
        log_line("unsupported build (need N3 0900/29024, G3 1400/32055 or 1600/38460)");
        return;
    }
    log_line2("target ", g_target->name);
    if (!g_resolve) {
        log_line("no resolver");
        return;
    }

    g_pthread_create = (fn_pcreate)g_resolve((void *)0, "pthread_create");
    g_dladdr = (fn_dladdr)g_resolve((void *)0, "dladdr");
    log_kv("pthread=", (unsigned long)g_pthread_create);
    log_kv("dladdr=", (unsigned long)g_dladdr);
    if (!g_pthread_create ||
        (g_target->lookup == MI_LOOKUP_GOT && !g_dladdr)) {
        log_line("missing libc symbols");
        return;
    }

    unsigned long tid = 0;
    if (g_pthread_create(&tid, 0, late_thread, 0) != 0) {
        log_line("pthread_create failed");
        return;
    }
    log_line("late thread started");
}

/* ---- entry points ------------------------------------------------------ */

#ifdef ODJI_LOADER
#ifndef RTLD_NOW
#define RTLD_NOW 2
#endif
#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 4
#endif
static void *g_ew_handle;
static void *odji_resolve(void *handle, const char *name)
{
    (void)handle;
    void *p = dlsym(RTLD_DEFAULT, name);
    if (p) return p;
    /* libew_gls.so is loaded RTLD_LOCAL by dji_glasses; resolve from its
     * handle explicitly (the E420Z loader does the same). */
    if (!g_ew_handle) {
        g_ew_handle = dlopen("libew_gls.so", RTLD_NOW | RTLD_NOLOAD);
        if (!g_ew_handle)
            g_ew_handle = dlopen("/system/lib64/libew_gls.so",
                                 RTLD_NOW | RTLD_NOLOAD);
    }
    if (g_ew_handle) p = dlsym(g_ew_handle, name);
    return p;
}

static int odji_init(void)
{
    g_resolve = odji_resolve;
    common_init();
    return 0;
}

static void odji_exit(void) { }

static const odji_mod_t MOD = {
    .name = "menu-inject",
    .version = "0.2.0",
    .api_version = ODJI_MOD_API_VERSION,
    .init = odji_init,
    .exit = odji_exit,
    .register_menu = 0,
};

ODJI_MOD_API_EXPORT const odji_mod_t *odji_mod_entry(void)
{
    return &MOD;
}
#endif

__attribute__((visibility("default")))
int natartos_mod_init(void *(*loader_dlsym)(void *, const char *))
{
    g_resolve = loader_dlsym;
    common_init();
    return 1;
}

__attribute__((visibility("default")))
int natartos_mod_register(void *(*loader_dlsym)(void *, const char *))
{
    (void)loader_dlsym;
    return 1;
}

/* ---- host-test hooks --------------------------------------------------- */
#ifdef ODJI_MENU_TEST
static int test_strict(void) { return g_target && g_target->strict; }
void odji_menu_test_reset(void)
{
    g_ds = 0; g_wrapped = 0; g_orig_size = 0; g_orig_at = 0;
    m_zero(g_ds_vmt, sizeof g_ds_vmt);
    g_ds_g3 = 0; g_ndsc = 0; m_zero(g_dsc, sizeof g_dsc);
    g_item_ready = 0; g_target = 0;
    g_new_str = 0; g_set_noi = 0; g_orig_reload = 0;
    g_vmt_item = 0; g_vmt_action = 0;
    m_zero(g_item, sizeof g_item); m_zero(g_act, sizeof g_act);
}
int  odji_menu_test_ntargets(void) { return MI_NTARGETS; }
const char *odji_menu_test_select(const char *buildprop)
{
    const struct mi_target *t = mi_select_target(buildprop);
    return t ? t->name : 0;
}
int  odji_menu_test_use_target(const char *buildprop)
{
    g_target = mi_select_target(buildprop);
    return g_target != 0;
}
int  odji_menu_test_strict(void) { return test_strict(); }
void odji_menu_test_set_classes(void *item_vmt, void *action_vmt)
{
    g_vmt_item = item_vmt; g_vmt_action = action_vmt;
}
/* Wrap ds the way the target's Reload hook does. */
int  odji_menu_test_wrap(void *ds)
{
    if (test_strict()) { int r = wrap_ds_g3(ds); if (r) g_ds_g3 = ds; return r; }
    if (!patch_ds(ds)) return 0;
    install_wrap(ds);
    return 1;
}
void *odji_menu_test_legacy_ds_vmt(void) { return g_ds_vmt; }
int  odji_menu_test_prepare(void *ds)
{
    return test_strict() ? prepare_item_g3(ds) : prepare_item(ds);
}
int  odji_menu_test_wrap_size(void *ds)
{
    return test_strict() ? wrap_size_g3(ds) : wrap_size(ds);
}
void *odji_menu_test_wrap_at(void *ds, int i)
{
    return test_strict() ? wrap_at_g3(ds, i) : wrap_at(ds, i);
}
void *odji_menu_test_item(void) { return g_item; }
void *odji_menu_test_action(void) { return g_act; }
void *odji_menu_test_action_fn(void) { return (void *)menu_action; }
void *odji_menu_test_action_id(void) { return &g_action_id; }
void odji_menu_test_set_newstr(fn_newstr f) { g_new_str = f; }
void odji_menu_test_set_reload(fn_voidp reload, fn_setnoi setnoi)
{
    g_orig_reload = reload; g_set_noi = setnoi;
}
void odji_menu_test_hook_reload(void *self)
{
    if (test_strict()) hook_reload_g3(self); else hook_reload(self);
}
int  odji_menu_test_is_a(const void *obj, const void *cls) { return ew_is_a(obj, cls); }
/* Identity checks for the currently selected target, with explicit pointers. */
int  odji_menu_test_check(void *reload, void *dismiss, void *post, void *vmain,
                          void *vitem, void *vact, const unsigned char *id,
                          unsigned long *bias)
{
    struct mi_syms s = { reload, dismiss, post, vmain, vitem, vact };
    if (!g_target || !mi_check_symbols(g_target, &s, bias)) return 0;
    if (!mi_check_build_id(g_target, id)) return -1;
    return 1;
}
unsigned long odji_menu_test_target_va(int which)
{
    switch (which) {
    case 0: return g_target->reload_va;
    case 1: return g_target->dismiss_va;
    case 2: return g_target->postreload_va;
    case 3: return g_target->vmt_main_va;
    case 4: return g_target->vmt_item_va;
    case 5: return g_target->vmt_action_va;
    default: return 0;
    }
}
const unsigned char *odji_menu_test_target_build_id(void) { return g_target->build_id; }
int  odji_menu_test_check_slots(void *reload, void *dismiss, void *post, void *vmain)
{
    struct mi_syms s = { reload, dismiss, post, vmain, 0, 0 };
    return mi_check_slots(&s);
}
const char *odji_menu_test_next_cmd(int *idx) { return menu_next_cmd(idx); }
#endif
