/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_homeicons: puts OpenDH's apps in the factory HOME program's own icon list.
 *
 * Loaded into /app/bin/AppHomeMenu with LD_PRELOAD. It touches no factory file.
 * When the wheel has fewer free places than apps, the LAST apps in the list get
 * them. The buttons of the OpenDH Home change give way to the wheel entries.
 * The factory fills a C++ model ("IconsModel") from tables compiled into the
 * program; after it does, our apps take over the SiriusXM Data, Blue Link and
 * SiriusXM rows of that model (the owner's choice), in the factory's own places, so
 * positions, sizes, labels, touch, knob order and counting are all the factory's own.
 * An app with no such row to take is appended. Nothing changes until taps on our
 * rows are sure to reach us.
 * A tap reaches the factory's EngineListener.LaunchApplication(); for our items
 * we run the configured command instead.
 *
 * Plain C against Qt 4.8 by mangled name (no C++ toolchain for the unit). The
 * layouts it relies on are checked at run time against the factory's own rows;
 * on any mismatch it changes nothing and HOME stays stock.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_APPS 4
#define MAX_TOTAL 10
#define APP_BASE 0x7000 /* nAppId of our items: far outside the factory enum */

typedef struct { int ref, alloc, size; unsigned short *data; } QStringData;
typedef struct { QStringData *d; } QString;
typedef struct { int ref, alloc, begin, end; unsigned flags; void *array[1]; } ListData;
typedef struct { int r, c; void *p; const void *m; } QModelIndex;

/* The factory item: a QObject (8 bytes) followed by the fields data() reads. */
typedef struct {
    void *vtable, *d_ptr;
    int viewId, appId;
    QString text, image;
    int unused18;
    int x, y;
    unsigned char enabled, pad25[7];
    unsigned char driving, pad2d[3];
} Item;

typedef struct { char label[48], image[200], command[256]; } App;

static App apps[MAX_APPS];
static int napps;
static void *models[4];
static int nmodels;
static const char *STATE = "/tmp/opendh-home";

static void logline(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n, fd;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    fd = open("/tmp/opendh-home/shim.log", O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd >= 0) { if (write(fd, buf, n) < 0) {} close(fd); }
}

/* ---------------------------------------------------------------- config */

/* One app per line: label|image path without _SIZE_n.png|command */
static void load_config(void)
{
    const char *path = getenv("ODH_HOME_CONF");
    char line[600];
    FILE *f = fopen(path ? path : "/tmp/opendh-home/apps.conf", "r");
    if (!f) { logline("no config: HOME stays stock"); return; }
    while (napps < MAX_APPS && fgets(line, sizeof line, f)) {
        char *image, *command, *end, probe[220];
        App *a = &apps[napps];
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        image = strchr(line, '|');
        command = image ? strchr(image + 1, '|') : NULL;
        if (!command) { logline("skipped, not label|image|command: %.60s", line); continue; }
        *image++ = 0;
        *command++ = 0;
        for (end = line; *end >= 32 && *end < 127; end++) {}
        snprintf(probe, sizeof probe, "%s_196_n.png", image);
        if (!line[0] || *end || strlen(line) >= sizeof a->label || image[0] != '/' ||
            strlen(image) >= sizeof a->image || !command[0] ||
            strlen(command) >= sizeof a->command || access(probe, R_OK) != 0) {
            logline("skipped, bad label, command or missing image: %.60s", line);
            continue;
        }
        strcpy(a->label, line);
        strcpy(a->image, image);
        strcpy(a->command, command);
        napps++;
    }
    fclose(f);
}

/* ---------------------------------------------------------------- Qt glue */

static void *next(const char *name)
{
    void *p = dlsym(RTLD_NEXT, name);
    if (!p) p = dlsym(RTLD_DEFAULT, name);
    if (!p) logline("missing symbol %s", name);
    return p;
}

static int qs_eq(const QString *s, const char *ascii)
{
    int i, n = strlen(ascii);
    if (!s || !s->d || s->d->size != n) return 0;
    for (i = 0; i < n; i++)
        if (s->d->data[i] != (unsigned char)ascii[i]) return 0;
    return 1;
}

static void qs_ascii(const QString *s, char *out, int size)
{
    int i, n = 0;
    if (s && s->d && s->d->size > 0 && s->d->size < 4096)
        for (i = 0; i < s->d->size && n < size - 1; i++)
            out[n++] = s->d->data[i] < 127 ? s->d->data[i] : '?';
    out[n] = 0;
}

static QStringData *qs_new(const char *ascii)
{
    static QStringData *(*make)(const char *, int);
    if (!make) make = next("_ZN7QString16fromAscii_helperEPKci");
    return make ? make(ascii, -1) : NULL;
}

static int row_count(void *model)
{
    typedef int (*fn)(void *, const QModelIndex *);
    QModelIndex root = {-1, -1, 0, 0};
    return ((fn)(*(void ***)model)[14])(model, &root);
}

static ListData *items_of(void *model) { return *(ListData **)((char *)model + 0x0c); }

/* The model must look exactly as read from the US 10.031 program, or we do nothing. */
static int layout_ok(void *model)
{
    ListData *l = items_of(model);
    int i, n = row_count(model);
    if (n < 1 || n > MAX_TOTAL || !l || l->ref != 1 || l->end - l->begin != n) return 0;
    for (i = 0; i < n; i++) {
        Item *it = l->array[l->begin + i];
        char image[160];
        if (!it || it->x < -100 || it->x > 1280 || it->y < -100 || it->y > 720) return 0;
        if (!it->text.d || !it->image.d) return 0;
        qs_ascii(&it->image, image, sizeof image);
        if (strncmp(image, "/app/share/images/", 18) && it->appId < APP_BASE) return 0;
    }
    return 1;
}

/*
 * The factory has compiled positions for the rows it built. With more rows than
 * that, spread them all evenly round the wheel, keeping the factory's knob order.
 * Top-left corners of each icon box, one row per total.
 */
static const short WHEEL[4][10][2] = {
    /* Index 0 is top left and the knob goes clockwise, as the factory orders its rows. */
    /* 7 */ {{232, 126}, {527, 103}, {824, 156}, {915, 320}, {700, 420}, {360, 420}, {137, 320}},
    /* 8 */ {{232, 126}, {527, 103}, {824, 156}, {915, 320}, {750, 420}, {527, 420}, {300, 420}, {137, 320}},
    /* 9 */ {{232, 126}, {527, 103}, {824, 126}, {945, 300}, {720, 420}, {560, 420}, {400, 420}, {240, 420}, {70, 300}},
    /*10 */ {{200, 126}, {420, 103}, {640, 103}, {860, 126}, {975, 300}, {755, 420}, {585, 420}, {415, 420}, {245, 420}, {60, 290}},
};

/* The factory has a size of art for each place: our files carry the same number. */
static int art_height(int size)
{
    return size == 180 ? 208 : size == 226 ? 256 : size == 246 ? 273 : 230;
}

static QStringData *art(const App *a, int size)
{
    char path[220];
    snprintf(path, sizeof path, "%s_%d", a->image, size);
    return qs_new(path);
}

/* The size of a row of ours, or of the factory row it is about to replace. */
static int size_of(const QString *image)
{
    char s[220], *p;
    int size;
    qs_ascii(image, s, sizeof s);
    if ((p = strstr(s, "/ico_home_"))) size = atoi(p + 10);
    else size = (p = strrchr(s, '_')) ? atoi(p + 1) : 0;
    /* we ship four sizes: the nearest one for any other the factory may use */
    if (size <= 0) return 196;
    return size < 188 ? 180 : size < 211 ? 196 : size < 236 ? 226 : 246;
}

static int ends(const char *s, const char *tail)
{
    size_t n = strlen(s), m = strlen(tail);
    return n >= m && !strcmp(s + n - m, tail);
}

static void become(Item *it, int app, int size)
{
    it->viewId = APP_BASE + app;
    it->appId = APP_BASE + app;
    it->text.d = qs_new(apps[app].label);
    it->image.d = art(&apps[app], size);
    it->enabled = 1;
    it->driving = 1;
}

/*
 * The config's last line is Apps: it takes Blue Link's place, at the back. The line
 * before it takes SiriusXM's, at the front. A third line takes SiriusXM Data's, at the
 * back left. Returns which apps found a place, as bits.
 */
static int replace(void *model, int rows)
{
    static const char *const ROW[] = {"_bluelink", "_sxm", "_sxmdata"};
    ListData *l = items_of(model);
    int i, k, placed = 0;
    for (i = 0; i < rows; i++) {
        Item *it = l->array[l->begin + i];
        char image[220];
        qs_ascii(&it->image, image, sizeof image);
        for (k = 0; k < 3 && k < napps && napps >= 2; k++) {
            int app = napps - 1 - k;
            if (!ends(image, ROW[k]) || (placed & 1 << app)) continue;
            become(it, app, size_of(&it->image));
            placed |= 1 << app;
            break;
        }
    }
    return placed;
}

static void layout(void *model)
{
    ListData *l = items_of(model);
    int n = l->end - l->begin, i;
    if (n < 7 || n > MAX_TOTAL) return;
    for (i = 0; i < n; i++) {
        Item *it = l->array[l->begin + i];
        it->x = WHEEL[n - 7][i][0];
        it->y = WHEEL[n - 7][i][1];
    }
}

/* Factory delegates already exist: tell them their x and y changed. */
static void moved(void *model, int rows)
{
    static void (*changed)(void *, const QModelIndex *, const QModelIndex *);
    QModelIndex a = {0, 0, 0, 0}, b = {0, 0, 0, 0};
    if (!changed) changed = next("_ZN18QAbstractItemModel11dataChangedERK11QModelIndexS2_");
    a.m = b.m = model;
    b.r = rows - 1;
    if (changed) changed(model, &a, &b);
}

static int hooked; /* taps on our rows reach us */

static void augment(void *model)
{
    static void (*begin)(void *, const QModelIndex *, int, int);
    static void (*end)(void *);
    static void (*qobject)(void *, void *);
    static void *(*append)(void *);
    static int busy;
    ListData *l;
    Item *first;
    QModelIndex root = {-1, -1, 0, 0};
    int i, k, n, at, add, placed, left[MAX_APPS], nleft = 0, replaced = 0;

    if (busy || !napps || !hooked) return;
    l = items_of(model);
    n = row_count(model);
    if (!layout_ok(model)) {
        logline("model not as expected (rows=%d): left stock", n);
        return;
    }
    for (i = 0; i < n; i++)
        if (((Item *)l->array[l->begin + i])->appId >= APP_BASE) return; /* already there */
    placed = replace(model, n);
    for (i = 0; i < napps; i++) {
        if (placed & 1 << i) replaced++;
        else left[nleft++] = i;
    }
    add = nleft;
    if (n + add > MAX_TOTAL) add = MAX_TOTAL - n;
    if (add <= 0) {
        if (nleft) logline("no free place on the wheel (%d factory rows)", n);
        if (replaced) moved(model, n);
        goto done;
    }
    /* the list is in rising priority */
    if (!begin) begin = next("_ZN18QAbstractItemModel15beginInsertRowsERK11QModelIndexii");
    if (!end) end = next("_ZN18QAbstractItemModel13endInsertRowsEv");
    if (!qobject) qobject = next("_ZN7QObjectC1EPS_");
    if (!append) append = next("_ZN9QListData6appendEv");
    if (!begin || !end || !qobject || !append) return;
    first = l->array[l->begin];
    /* Go in just before the factory's left-most icon, so factory icons keep their places. */
    at = 0;
    for (i = 1; i < n; i++)
        if (((Item *)l->array[l->begin + i])->x < ((Item *)l->array[l->begin + at])->x) at = i;
    if (at == 0) at = n;
    busy = 1;
    begin(model, &root, at, at + add - 1);
    for (i = 0; i < add; i++) {
        Item *it = calloc(1, sizeof *it);
        if (!it) break;
        qobject(it, NULL);
        become(it, left[nleft - add + i], 196);
        it->x = first->x;
        it->y = first->y;
        *(void **)append((char *)model + 0x0c) = it;
        /* append() may move the array; rotate the new row back to its place. */
        l = items_of(model);
        for (k = l->end - l->begin - 1; k > at + i; k--)
            l->array[l->begin + k] = l->array[l->begin + k - 1];
        l->array[l->begin + at + i] = it;
    }
    layout(model);
    end(model);
    moved(model, n + add);
done:
    l = items_of(model);
    for (i = 0; i < l->end - l->begin; i++) {
        Item *it = l->array[l->begin + i];
        char label[48];
        int size;
        if (it->appId < APP_BASE) continue;
        qs_ascii(&it->text, label, sizeof label);
        size = size_of(&it->image);
        /* where the icon's middle is, for whoever wants to tap it */
        logline("entry %s at %d %d", label, it->x + size / 2, it->y + art_height(size) / 2);
    }
    busy = 0;
    logline("%d app(s) took factory places and %d were added, %d factory rows before",
            replaced, add > 0 ? add : 0, n);
}

/*
 * The signed Home change (home_route/make_overlay.py) hides its own dashboard or
 * "Repair" tile only while this list really holds Apps or Repair; Apps leads to
 * Repair too, so it retires both tiles. Without this
 * library the two properties do not exist and both tiles are drawn.
 */
typedef void (*setprop_fn)(void *, const QString *, void *);
static setprop_fn real_setprop;

/* HOME gives each of its QML contexts its own list: each context hears about its own. */
static struct { void *ctx, *model; int told[2]; } screens[4];
static int nscreens;

static void watch(void *ctx, void *model)
{
    int i;
    for (i = 0; i < nscreens && screens[i].ctx != ctx; i++) {}
    if (i == 4) return;
    if (i == nscreens) {
        screens[i].ctx = ctx;
        screens[i].told[0] = screens[i].told[1] = -1;
        nscreens++;
    }
    screens[i].model = model;
}

static void tell(void)
{
    static const char *const LABEL[] = {"Apps", "Repair"};
    static const char *const NAME[] = {"OdhNativeApps", "OdhNativeRepair"};
    static void (*qobject)(void *, void *);
    static void *marker;
    static QString name[2];
    int k, s, i;
    if (!real_setprop) return;
    if (!qobject) qobject = next("_ZN7QObjectC1EPS_");
    if (!marker && qobject && (marker = calloc(1, 64))) qobject(marker, NULL);
    if (!marker) return;
    for (s = 0; s < nscreens; s++) {
        ListData *l = items_of(screens[s].model);
        for (k = 0; k < 2; k++) {
            int have = 0;
            for (i = l->begin; i < l->end; i++) {
                Item *it = l->array[i];
                if (it && it->appId >= APP_BASE && qs_eq(&it->text, LABEL[k])) have = 1;
            }
            if (k == 1 && screens[s].told[0] == 1) have = 1; /* Apps leads to Repair too */
            if (have == screens[s].told[k]) continue;
            screens[s].told[k] = have;
            if (!name[k].d) name[k].d = qs_new(NAME[k]);
            real_setprop(screens[s].ctx, &name[k], have ? marker : NULL);
            logline("%s from the native list: %s", LABEL[k], have ? "yes" : "no");
        }
    }
}

static int is_model(void *m)
{
    int i;
    for (i = 0; i < nmodels; i++)
        if (models[i] == m) return 1;
    return 0;
}

/* ---------------------------------------------------------------- launch */

static void run(const char *command)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            unsetenv("LD_PRELOAD");
            execl("/bin/sh", "sh", "-c", command, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

typedef int (*metacall_fn)(void *, int, int, void **);
static metacall_fn listener_metacall;
static int launch_index = -1;

static int our_metacall(void *self, int call, int id, void **a)
{
    if (call == 0 /* InvokeMetaMethod */ && id == launch_index && a && a[1]) {
        int app = *(int *)a[1] - APP_BASE;
        if (app >= 0 && app < napps) {
            logline("tap: %s -> %s", apps[app].label, apps[app].command);
            run(apps[app].command);
            return -1;
        }
    }
    return listener_metacall(self, call, id, a);
}

/* Give this one object a copy of its vtable whose qt_metacall sees our taps. */
static void hook_listener(void *obj)
{
    enum { SLOTS = 64, HEAD = 2 };
    static void **copy;
    int (*index_of)(const void *, const char *) = next("_ZNK11QMetaObject13indexOfMethodEPKc");
    void **vt = *(void ***)obj;
    const void *meta;
    Dl_info info;
    int n;
    if (!index_of || copy) return;
    meta = ((const void *(*)(void *))vt[0])(obj);
    launch_index = index_of(meta, "LaunchApplication(int,int,int,int,QString)");
    if (launch_index < 0) { logline("no LaunchApplication: taps not handled"); return; }
    for (n = 0; n < SLOTS && vt[n] && dladdr(vt[n], &info); n++) {}
    copy = calloc(SLOTS + HEAD, sizeof *copy);
    if (!copy || n < 3) return;
    memcpy(copy, vt - HEAD, (n + HEAD) * sizeof *copy);
    listener_metacall = (metacall_fn)vt[2];
    copy[HEAD + 2] = our_metacall;
    *(void ***)obj = copy + HEAD;
    logline("launch hook on method %d, %d virtuals", launch_index, n);
    hooked = 1;
    for (n = 0; n < nmodels; n++) augment(models[n]); /* lists seen before the hook */
    tell();
}

/* ---------------------------------------------------------------- interposed */

static volatile sig_atomic_t model_seen;

void _ZN19QDeclarativeContext18setContextPropertyERK7QStringP7QObject(void *ctx,
                                                                      const QString *name,
                                                                      void *obj)
{
    static void (*real)(void *, const QString *, void *);
    if (!real) real = next("_ZN19QDeclarativeContext18setContextPropertyERK7QStringP7QObject");
    if (obj && napps) {
        if (qs_eq(name, "IconsModel")) {
            if (!is_model(obj) && nmodels < 4) models[nmodels++] = obj;
            augment(obj);
            watch(ctx, obj);
            real_setprop = real;
            tell();
        } else if (qs_eq(name, "EngineListener")) {
            hook_listener(obj);
        }
    }
    real(ctx, name, obj);
    if (obj && qs_eq(name, "IconsModel")) model_seen = 1;
}

void _ZN18QAbstractItemModel13endInsertRowsEv(void *model)
{
    static void (*real)(void *);
    if (!real) real = next("_ZN18QAbstractItemModel13endInsertRowsEv");
    real(model);
    if (is_model(model)) {
        augment(model);
        tell();
    }
}

/* ---------------------------------------------------------------- start */

/*
 * A crash while HOME starts must not leave a black screen: the factory does not
 * reliably restart a HOME that dies at once. Replace ourselves, in the same
 * process, with the plain factory program.
 */
static char self_path[256];
static char **self_argv;
static volatile sig_atomic_t settled;
static const int CRASHES[] = {SIGSEGV, SIGABRT, SIGBUS, SIGILL, SIGFPE};

static void fall_back(int sig)
{
    sigset_t none;
    signal(sig, SIG_DFL);
    if (!settled) {
        static const char msg[] = "crashed while starting: running plain factory HOME\n";
        int fd = open("/tmp/opendh-home/shim.log", O_WRONLY | O_APPEND | O_CREAT, 0644);
        if (fd >= 0) { if (write(fd, msg, sizeof msg - 1) < 0) {} close(fd); }
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        execv(self_path, self_argv); /* LD_PRELOAD is already unset */
    }
    raise(sig);
}

/* Alive for a while: tell the start wrapper this HOME is good. */
static void *healthy(void *arg)
{
    unsigned i;
    sleep(20);
    settled = 1;
    /*
     * Hand back only what is still ours. HOME installs its own crash handlers
     * after us, and the screen manager's restart of a crashed HOME needs them.
     */
    for (i = 0; i < sizeof CRASHES / sizeof *CRASHES; i++) {
        struct sigaction now;
        if (sigaction(CRASHES[i], NULL, &now) == 0 && now.sa_handler == fall_back)
            signal(CRASHES[i], SIG_DFL);
    }
    while (!model_seen) sleep(1); /* HOME stuck before its icons: never healthy */
    unlink("/tmp/opendh-home/tries");
    { /* which HOME is good, for the keeper */
        char pid[16];
        int fd = open("/tmp/opendh-home/healthy", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int n = snprintf(pid, sizeof pid, "%d\n", (int)getpid());
        if (fd >= 0) { if (write(fd, pid, n) < 0) {} close(fd); }
    }
    logline("healthy after 20 s");
    return arg;
}

__attribute__((constructor)) static void start(int argc, char **argv)
{
    ssize_t n = readlink("/proc/self/exe", self_path, sizeof self_path - 1);
    pthread_t t;
    unsigned i;
    if (n <= 0 || argc < 1) return;
    self_path[n] = 0;
    if (!strstr(self_path, "AppHomeMenu")) return;
    if (getenv("ODH_SELFTEST")) _exit(42); /* boot_hook's rehearsal */
    self_argv = argv;
    unsetenv("LD_PRELOAD"); /* nothing HOME starts inherits us */
    for (i = 0; i < sizeof CRASHES / sizeof *CRASHES; i++)
        signal(CRASHES[i], fall_back);
    mkdir(STATE, 0755);
    load_config();
    logline("loaded pid %d, %d app(s)", (int)getpid(), napps);
    if (pthread_create(&t, NULL, healthy, NULL) == 0) pthread_detach(t);
}
