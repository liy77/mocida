/* Views for a program on its own thread: see uikit/native_app.h.
 *
 * The program writes to `stage` under the lock. The UI thread copies it to `live`, which is
 * the one the host reads, when the host polls. No host is called with the lock held. */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <uikit/native_app.h>
#include "platform.h"
#ifdef MOCIDA_NATIVE_UIKIT
#include "uikit_host.h"
#endif

#ifdef _WIN32
#include <windows.h>
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
static void enter(void) { AcquireSRWLockExclusive(&lock); }
static void leave(void) { ReleaseSRWLockExclusive(&lock); }
static void wake(void) { WakeAllConditionVariable(&changed); }
static int64_t clock_ms(void) { return (int64_t)GetTickCount64(); }
static void wait_for(int64_t ms) {
    SleepConditionVariableSRW(&changed, &lock, ms < 0 ? INFINITE : (DWORD)ms, 0);
}
#else
#include <errno.h>
#include <pthread.h>
#include <sys/time.h>
#include <time.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static void enter(void) { pthread_mutex_lock(&lock); }
static void leave(void) { pthread_mutex_unlock(&lock); }
static void wake(void) { pthread_cond_broadcast(&changed); }
static int64_t clock_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
static void wait_for(int64_t ms) {
    if (ms < 0) {
        pthread_cond_wait(&changed, &lock);
        return;
    }
    struct timeval now;
    gettimeofday(&now, NULL);
    const int64_t usec = now.tv_usec + (ms % 1000) * 1000;
    const struct timespec until = {
        (time_t)(now.tv_sec + ms / 1000 + usec / 1000000), (long)(usec % 1000000) * 1000
    };
    pthread_cond_timedwait(&changed, &lock, &until);
}
#endif

enum { CONTROLS_MAX = 1024, EVENTS_MAX = 512 };

typedef struct {
    char *title;
    int32_t width, height, flags, material, count;
    UINativeControl controls[CONTROLS_MAX];
    UINativeContainerInfo info[CONTROLS_MAX];
    int32_t tags[CONTROLS_MAX];
} Model;

typedef struct {
    int32_t control, value, tag;
    char *text;
} Event;

static Model draft, stage, live;
static int building;  /* changes go to the draft */
static int waiting;   /* the stage is a view that the UI thread has not taken yet */
static int dirty;     /* the stage has changes for the running view */
static int renewing;  /* the view that waits is the next state of the running one */
static int32_t animation; /* milliseconds for the changes that were not taken yet */
static int finished, closed, result;
static int32_t areaWidth, areaHeight;
static Event events[EVENTS_MAX];
static int firstEvent, eventCount;
static Event current;
static int (*programMain)(void);
/* Text the host may still be reading; freed when it has taken newer text. */
static char *retired[CONTROLS_MAX * 3];
static int retiredCount;

static char *copy(const char *text) {
    if (!text) return NULL;
    const size_t size = strlen(text) + 1;
    char *out = malloc(size);
    if (out) memcpy(out, text, size);
    return out;
}

static int same(const char *a, const char *b) {
    return a == b || (a && b && !strcmp(a, b));
}

static void clear(Model *m) {
    for (int i = 0; i < m->count; ++i) {
        free((char *)m->controls[i].text);
        free((char *)m->controls[i].assetPath);
        free((char *)m->controls[i].fontFamily);
    }
    free(m->title);
    memset(m, 0, sizeof(*m));
}

static void duplicate(Model *to, const Model *from) {
    clear(to);
    *to = *from;
    to->title = copy(from->title);
    for (int i = 0; i < to->count; ++i) {
        to->controls[i].text = copy(from->controls[i].text);
        to->controls[i].assetPath = copy(from->controls[i].assetPath);
        to->controls[i].fontFamily = copy(from->controls[i].fontFamily);
    }
}

/* Lock held. An edit or a new size replaces the one the program has not seen yet. */
static int push(int32_t control, int32_t value, const char *text) {
    if (finished) return 0;
    if (eventCount && control != UI_NATIVE_APP_POSTED) {
        Event *last = &events[(firstEvent + eventCount - 1) % EVENTS_MAX];
        if (last->control == control && control == UI_NATIVE_APP_LAYOUT) return 1;
        if (last->control == control && last->value == value && last->text && text) {
            char *next = copy(text);
            if (!next) return 0;
            free(last->text);
            last->text = next;
            return 1;
        }
    }
    if (eventCount == EVENTS_MAX) return 0;
    Event *e = &events[(firstEvent + eventCount++) % EVENTS_MAX];
    e->control = control;
    e->value = value;
    e->tag = control >= 0 && control < stage.count ? stage.tags[control] : 0;
    e->text = copy(text);
    wake();
    return 1;
}

/* ---- UI thread */

static void retire(const char **slot, const char *text) {
    if (same(*slot, text)) return;
    char *next = copy(text);
    if (text && !next) return;
    if (*slot) retired[retiredCount++] = (char *)*slot;
    *slot = next;
}

/* Lock held. */
static void take_changes(void) {
    while (retiredCount) free(retired[--retiredCount]);
    for (int i = 0; i < live.count && i < stage.count; ++i) {
        UINativeControl *to = &live.controls[i];
        const UINativeControl *from = &stage.controls[i];
        const char *text = to->text, *asset = to->assetPath, *family = to->fontFamily;
        retire(&text, from->text);
        retire(&asset, from->assetPath);
        retire(&family, from->fontFamily);
        *to = *from;
        to->text = text;
        to->assetPath = asset;
        to->fontFamily = family;
        live.info[i].contentHeight = stage.info[i].contentHeight;
    }
    dirty = 0;
}

static int same_control(const Model *a, const Model *b, int32_t i) {
    return i >= 0 && i < a->count && i < b->count && a->controls[i].kind == b->controls[i].kind &&
        a->info[i].parent == b->info[i].parent;
}

static int on_event(void *user, int32_t index, int32_t value, const char *text) {
    (void)user;
    enter();
    if (waiting ? renewing && same_control(&live, &stage, index) : index >= 0 && index < live.count) {
        UINativeControl *c = &live.controls[index], *s = &stage.controls[index];
        if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) && text) {
            /* What the person typed is the text now: a later change must not undo it. */
            char *kept = copy(text);
            if (kept) {
                free((char *)s->text);
                s->text = kept;
            }
            dirty = 1;
        } else if (c->kind == UI_NATIVE_RADIO) {
            for (int i = 0; i < live.count; ++i)
                if (live.controls[i].kind == UI_NATIVE_RADIO && same_control(&live, &stage, i))
                    stage.controls[i].value = live.controls[i].value;
        } else if (c->kind == UI_NATIVE_TOGGLE || c->kind == UI_NATIVE_CHECKBOX ||
                   c->kind == UI_NATIVE_SLIDER) {
            c->value = s->value = value;
        }
        push(index, value, text);
    }
    leave();
    return 0;
}

static void on_layout(void *user, int32_t width, int32_t height) {
    (void)user;
    enter();
    if (width != areaWidth || height != areaHeight) {
        areaWidth = width;
        areaHeight = height;
        push(UI_NATIVE_APP_LAYOUT, 0, NULL);
    }
    leave();
}

static int on_poll(void *user) {
    (void)user;
    int answer = 0;
    enter();
    if (waiting || finished) {
        answer = 1;
#ifdef MOCIDA_NATIVE_UIKIT
        /* The host goes on with the same view and takes its next state in present. */
        if (renewing && !finished) answer = 0;
#endif
    } else if (dirty) {
        take_changes();
#ifdef MOCIDA_NATIVE_UIKIT
        if (animation) mocida_uikit_animate(animation);
#endif
        animation = 0;
        answer = UI_NATIVE_SIGNAL_REDRAW;
    }
    leave();
    return answer;
}

/* Lock held: makes the stage the view to run. */
static UINativeView take_view(void) {
    while (retiredCount) free(retired[--retiredCount]);
    duplicate(&live, &stage);
    waiting = dirty = renewing = 0;
    UINativeView view = {0};
    view.title = live.title;
    view.width = live.width;
    view.height = live.height;
    view.flags = live.flags;
    view.material = live.material;
    view.controls = live.controls;
    view.count = live.count;
    view.onEvent = on_event;
    view.onLayout = on_layout;
    view.onPoll = on_poll;
    return view;
}

static void program_done(int code) {
    enter();
    result = code;
    finished = 1;
    wake();
    leave();
    UINative_RequestPoll();
}

#ifdef MOCIDA_NATIVE_UIKIT
static void view_done(void *context, int code) {
    (void)context;
    (void)code;
    enter();
    if (!waiting && !finished) {
        closed = 1;
        push(UI_NATIVE_APP_CLOSED, 0, NULL);
    }
    leave();
}

static void present(void *context) {
    (void)context;
    static UINativeView view;
    enter();
    const int ready = waiting, next = renewing;
    if (ready) {
        view = take_view();
        if (animation) mocida_uikit_animate(animation);
        animation = 0;
    }
    leave();
    if (ready && (next ? mocida_uikit_renew : mocida_uikit_present)(&view, live.info, view_done, NULL) != UI_NATIVE_COMPLETE)
        view_done(NULL, UI_NATIVE_ERROR);
}
#endif

/* ---- the program's thread */

#ifdef _WIN32
static DWORD WINAPI program_thread(void *context) {
    (void)context;
    program_done(programMain());
    return 0;
}
#else
static void *program_thread(void *context) {
    (void)context;
    const int code = programMain();
    program_done(code);
#ifdef MOCIDA_NATIVE_UIKIT
    exit(code);
#endif
    return NULL;
}
#endif

static int start_program(void) {
    const size_t stack = 4u << 20;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, stack, program_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!thread) return 0;
    CloseHandle(thread);
    return 1;
#else
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    const int ok = pthread_create(&thread, &attributes, program_thread, NULL) == 0;
    pthread_attr_destroy(&attributes);
    return ok;
#endif
}

#ifdef MOCIDA_NATIVE_UIKIT
static void ready(void *context) {
    (void)context;
    mocida_uikit_size(&areaWidth, &areaHeight);
    if (!start_program()) abort();
}

int UINativeApp_Main(int (*program)(void)) {
    if (!program || programMain) return UI_NATIVE_INVALID;
    programMain = program;
    mocida_uikit_main(ready, NULL);
    return UI_NATIVE_ERROR;
}
#else
int UINativeApp_Main(int (*program)(void)) {
    if (!program || programMain) return UI_NATIVE_INVALID;
    programMain = program;
    if (!start_program()) return UI_NATIVE_ERROR;
    enter();
    for (;;) {
        while (!finished && (!waiting || closed)) wait_for(-1);
        if (finished) break;
        const UINativeView view = take_view();
        animation = 0;
        leave();
        UINative_RunTree(&view, live.info);
        enter();
        if (!waiting && !finished) {
            closed = 1;
            push(UI_NATIVE_APP_CLOSED, 0, NULL);
        }
    }
    const int code = result;
    programMain = NULL;
    leave();
    return code;
}
#endif

void UINativeApp_Begin(const char *title, int32_t width, int32_t height, int32_t flags) {
    enter();
    clear(&draft);
    draft.title = copy(title);
    draft.width = width;
    draft.height = height;
    draft.flags = flags;
    building = 1;
    leave();
}

void UINativeApp_Material(int32_t material) {
    enter();
    draft.material = material;
    leave();
}

/* Kinds that need a list of labels, a callback or a surface, which this interface lacks. */
static int needs_more(int32_t kind) {
    return kind == UI_NATIVE_TABS || kind == UI_NATIVE_TABS_DYNAMIC || kind == UI_NATIVE_SEGMENTED ||
        kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS || kind == UI_NATIVE_CANVAS || kind == UI_NATIVE_SURFACE;
}

int32_t UINativeApp_Add(int32_t kind, int32_t parent, const char *text) {
    int32_t id = -1;
    if (needs_more(kind)) return id;
    enter();
    if (building && draft.count < CONTROLS_MAX) {
        id = draft.count++;
        UINativeControl *c = &draft.controls[id];
        c->kind = kind;
        c->text = copy(text);
        c->width = c->height = 1;
        draft.info[id].parent = parent;
    }
    leave();
    return id;
}

static int32_t show(int next) {
    enter();
    const int ok = building && draft.count > 0 && !finished && !closed;
    if (ok) {
        /* The next state of a view that is still waiting is just that view. */
        renewing = next && stage.count && (!waiting || renewing);
        int keep[CONTROLS_MAX];
        for (int i = 0; i < CONTROLS_MAX; ++i) keep[i] = next && same_control(&stage, &draft, i);
        for (int i = 0; i < draft.count; ++i) {
            UINativeControl *c = &draft.controls[i];
            if (!keep[i] || (c->kind != UI_NATIVE_INPUT && c->kind != UI_NATIVE_TEXTAREA)) continue;
            free((char *)c->text);
            c->text = stage.controls[i].text;
            stage.controls[i].text = NULL;
        }
        clear(&stage);
        stage = draft; /* takes its text */
        memset(&draft, 0, sizeof(draft));
        building = 0;
        waiting = 1;
        /* What was done to a control that is gone means nothing to this view. */
        const int queued = eventCount;
        eventCount = 0;
        for (int i = 0; i < queued; ++i) {
            const Event e = events[(firstEvent + i) % EVENTS_MAX];
            if (e.control >= 0 && !(e.control < CONTROLS_MAX && keep[e.control])) free(e.text);
            else events[(firstEvent + eventCount++) % EVENTS_MAX] = e;
        }
        wake();
    }
    leave();
    if (ok) {
#ifdef MOCIDA_NATIVE_UIKIT
        mocida_uikit_later(present, NULL);
#else
        UINative_RequestPoll();
#endif
    }
    return ok;
}

int32_t UINativeApp_Show(void) { return show(0); }
int32_t UINativeApp_Renew(void) { return show(1); }

void UINativeApp_Animate(int32_t milliseconds) {
    enter();
    animation = milliseconds < 0 ? 0 : milliseconds > 2000 ? 2000 : milliseconds;
    leave();
}

/* Lock held until edited(). NULL when there is no such control. */
static UINativeControl *edit(int32_t id) {
    enter();
    Model *m = building ? &draft : &stage;
    return id >= 0 && id < m->count ? &m->controls[id] : NULL;
}

/* The UI thread is told when the program waits, so that it takes a group of changes at once. */
static void edited(void) {
    if (!building) dirty = 1;
    leave();
}

void UINativeApp_Tag(int32_t id, int32_t tag) {
    enter();
    Model *m = building ? &draft : &stage;
    if (id >= 0 && id < m->count) m->tags[id] = tag;
    leave();
}

static void set_text(const char **slot, const char *text) {
    if (same(*slot, text)) return;
    free((char *)*slot);
    *slot = copy(text);
}

void UINativeApp_Place(int32_t id, int32_t x, int32_t y, int32_t width, int32_t height) {
    UINativeControl *c = edit(id);
    if (c) {
        c->x = x < 0 ? 0 : x;
        c->y = y < 0 ? 0 : y;
        c->width = width < 1 ? 1 : width;
        c->height = height < 1 ? 1 : height;
    }
    edited();
}

void UINativeApp_Text(int32_t id, const char *text) {
    UINativeControl *c = edit(id);
    if (c) set_text(&c->text, text);
    edited();
}

void UINativeApp_Value(int32_t id, int32_t value) {
    UINativeControl *c = edit(id);
    if (c) c->value = value;
    edited();
}

void UINativeApp_Range(int32_t id, int32_t minimum, int32_t maximum) {
    UINativeControl *c = edit(id);
    if (c) {
        c->minimum = minimum;
        c->maximum = maximum;
    }
    edited();
}

void UINativeApp_Font(int32_t id, int32_t size, int32_t bold) {
    UINativeControl *c = edit(id);
    if (c) {
        c->fontSize = size;
        c->bold = bold;
    }
    edited();
}

void UINativeApp_Family(int32_t id, const char *family) {
    UINativeControl *c = edit(id);
    if (c) set_text(&c->fontFamily, family && *family ? family : NULL);
    edited();
}

static int32_t measure(int32_t id, int32_t width, int down) {
#ifdef MOCIDA_NATIVE_UIKIT
    UINativeControl *from = edit(id);
    UINativeControl c = {0};
    if (from) {
        c = *from;
        c.text = copy(from->text);
        c.fontFamily = copy(from->fontFamily);
    }
    leave();
    int32_t size[2] = {0, 0};
    if (c.kind) mocida_uikit_measure(&c, width < 1 ? 1 : width, &size[0], &size[1]);
    free((char *)c.text);
    free((char *)c.fontFamily);
    return size[down];
#else
    (void)id;
    (void)width;
    (void)down;
    return 0;
#endif
}

int32_t UINativeApp_TextHeight(int32_t id, int32_t width) { return measure(id, width, 1); }
int32_t UINativeApp_TextWidth(int32_t id, int32_t width) { return measure(id, width, 0); }

void UINativeApp_Color(int32_t id, int64_t argb) {
    UINativeControl *c = edit(id);
    if (c) c->textColor = (uint32_t)argb;
    edited();
}

void UINativeApp_Asset(int32_t id, const char *path, int32_t fit) {
    UINativeControl *c = edit(id);
    if (c) {
        set_text(&c->assetPath, path);
        c->imageFit = fit;
    }
    edited();
}

void UINativeApp_Fill(int32_t id, int32_t mode, int64_t first, int64_t second, int32_t radius) {
    UINativeControl *c = edit(id);
    if (c) {
        c->imageFit = mode;
        c->textColor = (uint32_t)first;
        c->value = (int32_t)(uint32_t)second;
        c->minimum = radius;
    }
    edited();
}

void UINativeApp_Glass(int32_t id, int32_t radius, int64_t tint) {
    UINativeControl *c = edit(id);
    if (c && c->kind == UI_NATIVE_MATERIAL_REGION) {
        const UINativeRegionStyle style = {
            .material = UI_NATIVE_MATERIAL_GLASS, .tint = tint ? (uint32_t)tint | 0xff000000u : 0,
            .radius = radius < 0 ? 0.f : radius > 512 ? 512.f : (float)radius,
            .blur = 14.f, .opacity = tint ? 0.5f : 0.3f, .refraction = 0.5f };
        UINative_InitMaterialRegion(c, &style);
    }
    edited();
}

void UINativeApp_Document(int32_t id, int32_t height) {
    if (edit(id)) (building ? &draft : &stage)->info[id].contentHeight = height;
    edited();
}

int32_t UINativeApp_Width(void) {
    enter();
    const int32_t width = areaWidth;
    leave();
    return width;
}

int32_t UINativeApp_Height(void) {
    enter();
    const int32_t height = areaHeight;
    leave();
    return height;
}

int32_t UINativeApp_Next(int32_t milliseconds) {
    enter();
    const int tell = dirty && !waiting;
    leave();
    if (tell) UINative_RequestPoll();
    const int64_t until = milliseconds < 0 ? -1 : clock_ms() + milliseconds;
    enter();
    free(current.text);
    memset(&current, 0, sizeof(current));
    while (!eventCount && !closed) {
        const int64_t left = until < 0 ? -1 : until - clock_ms();
        if (until >= 0 && left <= 0) break;
        wait_for(left);
    }
    if (eventCount) {
        current = events[firstEvent];
        firstEvent = (firstEvent + 1) % EVENTS_MAX;
        --eventCount;
    } else {
        current.control = closed ? UI_NATIVE_APP_CLOSED : UI_NATIVE_APP_TIMEOUT;
    }
    const int32_t control = current.control;
    leave();
    return control;
}

int32_t UINativeApp_EventValue(void) { return current.value; }
int32_t UINativeApp_EventTag(void) { return current.tag; }
const char *UINativeApp_EventText(void) { return current.text ? current.text : ""; }

int32_t UINativeApp_Post(int32_t code, const char *text) {
    enter();
    const int ok = push(UI_NATIVE_APP_POSTED, code, text ? text : "");
    leave();
    return ok;
}
