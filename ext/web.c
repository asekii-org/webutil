/* webutil: WPE WebKit pages rendered offscreen and driven from any thread.
 *
 * One engine thread owns a GMainContext, every WebKit object and a WPEDisplay of our own (WuDisplay) whose
 * views (WuView) hand each rendered buffer to the host instead of a screen. Host calls copy their arguments
 * into commands that run on the engine thread in the order they were made; the engine queues events and
 * frames for the host and signals each view's eventfd. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <wpe/webkit.h>
#include <wpe/wpe-platform.h>
#include <xf86drm.h>

#define API __attribute__((visibility("default")))
#define ERRLEN 256
#define MAX_DAMAGE 32
#define DRM_FORMAT_ARGB8888 0x34325241u /* 'AR24' */

enum { FRAME_NONE, FRAME_DMABUF, FRAME_PIXELS };

enum {
  EV_TITLE = 1,
  EV_URI,
  EV_LOAD,
  EV_LOAD_FAILED,
  EV_PROGRESS,
  EV_CURSOR,
  EV_CRASHED,
  EV_CLOSE,
  EV_SCRIPT,
  EV_HISTORY,
};

enum {
  CMD_LOAD_URI,
  CMD_LOAD_HTML,
  CMD_RELOAD,
  CMD_STOP,
  CMD_BACK,
  CMD_FORWARD,
  CMD_RESIZE,
  CMD_POINTER_MOVE,
  CMD_POINTER_DOWN,
  CMD_POINTER_UP,
  CMD_POINTER_LEAVE,
  CMD_SCROLL,
  CMD_KEY_DOWN,
  CMD_KEY_UP,
  CMD_FOCUS,
  CMD_EVALUATE,
  CMD_PRESENTED,
  CMD_CLOSE,
};

typedef struct {
  int32_t kind;
  int32_t width;
  int32_t height;
  uint32_t fourcc;
  int32_t planes;
  int32_t fd[4];
  uint32_t offset[4];
  uint32_t stride[4];
  uint64_t modifier;
  const uint8_t *pixels;
  uint64_t size;
  int32_t damage_count; /* -1: the whole frame */
  int32_t damage[MAX_DAMAGE * 4];
} wu_frame;

typedef struct {
  int32_t type;
  int32_t code;
  double value;
  int64_t id;
  char *text;
  char *text2;
} wu_event;

typedef struct {
  double progress;
  int32_t loading;
  int32_t can_go_back;
  int32_t can_go_forward;
} wu_state;

/* What the host holds of a view. Fields under `lock` are shared; the rest belong to the engine thread. */
typedef struct {
  gint refs;
  pthread_mutex_t lock;
  int fd;
  int closed;
  /* shared */
  char *title;
  char *uri;
  wu_state state;
  GQueue events;
  WPEBuffer *ready;
  int ready_damage;
  int32_t damage[MAX_DAMAGE * 4];
  WPEBuffer *shown;
  /* engine */
  WebKitWebView *web;
  WPEView *view;
  WPEToplevel *toplevel;
  WPEModifiers buttons;
  guint presses;
  double x, y;
  int pointer_in;
} wu_view;

typedef struct {
  int op;
  wu_view *v;
  char *s1;
  char *s2;
  double a, b, c, d;
  int32_t i1, i2;
  int64_t id;
  WPEBuffer *buf1;
  WPEBuffer *buf2;
} cmd;

static struct {
  pthread_once_t once;
  pthread_mutex_t lock;
  pthread_cond_t cond;
  int started;
  char err[ERRLEN];
  GMainContext *ctx;
  WPEDisplay *display;
  GHashTable *sessions;
  WebKitNetworkSession *ephemeral;
  /* Our own context, never disposed: WebKit's default one is disposed
     at exit on the exiting thread, not the engine's, which aborts once
     its process cache holds a process. */
  WebKitWebContext *context;
  GQueue cmds;
  int scheduled;
  int cpu;
} engine = {.once = PTHREAD_ONCE_INIT, .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};

static void set_err(char *err, const char *message) {
  if (err)
    snprintf(err, ERRLEN, "%s", message ? message : "unknown error");
}

/* ---- the view's host state ---- */

static wu_view *view_ref(wu_view *v) {
  g_atomic_int_inc(&v->refs);
  return v;
}

static void view_unref(wu_view *v) {
  if (!g_atomic_int_dec_and_test(&v->refs))
    return;
  wu_event *ev;
  while ((ev = g_queue_pop_head(&v->events))) {
    g_free(ev->text);
    g_free(ev->text2);
    g_free(ev);
  }
  g_free(v->title);
  g_free(v->uri);
  pthread_mutex_destroy(&v->lock);
  g_free(v);
}

/* Wakes the host; under v->lock. */
static void wake(wu_view *v) {
  if (v->closed)
    return;
  uint64_t one = 1;
  ssize_t written = write(v->fd, &one, sizeof one);
  (void)written;
}

static void push_event(wu_view *v, int type, int code, double value, int64_t id, const char *text,
                       const char *text2) {
  wu_event *ev = g_new0(wu_event, 1);
  ev->type = type;
  ev->code = code;
  ev->value = value;
  ev->id = id;
  ev->text = g_strdup(text);
  ev->text2 = g_strdup(text2);
  pthread_mutex_lock(&v->lock);
  if (v->closed) {
    g_free(ev->text);
    g_free(ev->text2);
    g_free(ev);
  } else {
    g_queue_push_tail(&v->events, ev);
    wake(v);
  }
  pthread_mutex_unlock(&v->lock);
}

/* ---- WuView: hands buffers to the host ---- */

#define WU_TYPE_VIEW (wu_view_object_get_type())
G_DECLARE_FINAL_TYPE(WuView, wu_view_object, WU, VIEW, WPEView)

struct _WuView {
  WPEView parent;
  wu_view *host;
};

G_DEFINE_FINAL_TYPE(WuView, wu_view_object, WPE_TYPE_VIEW)

static gboolean wu_view_render_buffer(WPEView *view, WPEBuffer *buffer, const WPERectangle *rects, guint n_rects,
                                      GError **error) {
  (void)error;
  wu_view *v = WU_VIEW(view)->host;
  if (!v) {
    wpe_view_buffer_rendered(view, buffer);
    wpe_view_buffer_released(view, buffer);
    return TRUE;
  }
  pthread_mutex_lock(&v->lock);
  WPEBuffer *dropped = v->ready;
  v->ready = g_object_ref(buffer);
  if (!rects || n_rects == 0 || n_rects > MAX_DAMAGE) {
    v->ready_damage = -1;
  } else {
    v->ready_damage = (int)n_rects;
    for (guint i = 0; i < n_rects; i++) {
      v->damage[i * 4] = rects[i].x;
      v->damage[i * 4 + 1] = rects[i].y;
      v->damage[i * 4 + 2] = rects[i].width;
      v->damage[i * 4 + 3] = rects[i].height;
    }
  }
  wake(v);
  pthread_mutex_unlock(&v->lock);
  if (dropped) {
    wpe_view_buffer_rendered(view, dropped);
    wpe_view_buffer_released(view, dropped);
    g_object_unref(dropped);
  }
  return TRUE;
}

static void wu_view_set_cursor_from_name(WPEView *view, const char *name) {
  wu_view *v = WU_VIEW(view)->host;
  if (v)
    push_event(v, EV_CURSOR, 0, 0, 0, name, NULL);
}

static gboolean wu_view_lock_pointer(WPEView *view) {
  (void)view;
  return FALSE;
}

static void wu_view_object_class_init(WuViewClass *klass) {
  WPEViewClass *view_class = WPE_VIEW_CLASS(klass);
  view_class->render_buffer = wu_view_render_buffer;
  view_class->set_cursor_from_name = wu_view_set_cursor_from_name;
  view_class->lock_pointer = wu_view_lock_pointer;
}

static void wu_view_object_init(WuView *self) { self->host = NULL; }

/* ---- WuToplevel: a window of one view, sized by the host ---- */

#define WU_TYPE_TOPLEVEL (wu_toplevel_get_type())
G_DECLARE_FINAL_TYPE(WuToplevel, wu_toplevel, WU, TOPLEVEL, WPEToplevel)

struct _WuToplevel {
  WPEToplevel parent;
};

G_DEFINE_FINAL_TYPE(WuToplevel, wu_toplevel, WPE_TYPE_TOPLEVEL)

static gboolean resize_view(WPEToplevel *toplevel, WPEView *view, gpointer data) {
  (void)data;
  int width, height;
  wpe_toplevel_get_size(toplevel, &width, &height);
  wpe_view_resized(view, width, height);
  return FALSE;
}

static gboolean wu_toplevel_resize(WPEToplevel *toplevel, int width, int height) {
  wpe_toplevel_resized(toplevel, width, height);
  wpe_toplevel_foreach_view(toplevel, resize_view, NULL);
  return TRUE;
}

static gboolean wu_toplevel_set_fullscreen(WPEToplevel *toplevel, gboolean fullscreen) {
  WPEToplevelState state = wpe_toplevel_get_state(toplevel);
  state = fullscreen ? (state | WPE_TOPLEVEL_STATE_FULLSCREEN) : (state & ~WPE_TOPLEVEL_STATE_FULLSCREEN);
  wpe_toplevel_state_changed(toplevel, state);
  return TRUE;
}

static void wu_toplevel_constructed(GObject *object) {
  G_OBJECT_CLASS(wu_toplevel_parent_class)->constructed(object);
  wpe_toplevel_state_changed(WPE_TOPLEVEL(object), WPE_TOPLEVEL_STATE_ACTIVE);
}

static void wu_toplevel_class_init(WuToplevelClass *klass) {
  G_OBJECT_CLASS(klass)->constructed = wu_toplevel_constructed;
  WPEToplevelClass *toplevel_class = WPE_TOPLEVEL_CLASS(klass);
  toplevel_class->resize = wu_toplevel_resize;
  toplevel_class->set_fullscreen = wu_toplevel_set_fullscreen;
}

static void wu_toplevel_init(WuToplevel *self) { (void)self; }

/* ---- WuDisplay: no screen, the GPU's render node ---- */

#define WU_TYPE_DISPLAY (wu_display_get_type())
G_DECLARE_FINAL_TYPE(WuDisplay, wu_display, WU, DISPLAY, WPEDisplay)

struct _WuDisplay {
  WPEDisplay parent;
  WPEDRMDevice *device;
  int device_known;
};

G_DEFINE_FINAL_TYPE(WuDisplay, wu_display, WPE_TYPE_DISPLAY)

static gboolean wu_display_connect(WPEDisplay *display, GError **error) {
  (void)display;
  (void)error;
  return TRUE;
}

static WPEView *wu_display_create_view(WPEDisplay *display) {
  return WPE_VIEW(g_object_new(WU_TYPE_VIEW, "display", display, NULL));
}

static WPEToplevel *wu_display_create_toplevel(WPEDisplay *display, guint max_views) {
  (void)max_views;
  return WPE_TOPLEVEL(g_object_new(WU_TYPE_TOPLEVEL, "display", display, "max-views", 1, NULL));
}

static gpointer wu_display_get_egl_display(WPEDisplay *display, GError **error) {
  (void)display;
  const char *extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
  if (!extensions || !strstr(extensions, "EGL_MESA_platform_surfaceless")) {
    g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_NOT_SUPPORTED,
                        "EGL has no surfaceless platform");
    return NULL;
  }
  EGLDisplay egl = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
  if (egl == EGL_NO_DISPLAY) {
    g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_NOT_SUPPORTED,
                        "cannot open a surfaceless EGL display");
    return NULL;
  }
  return egl;
}

static WPEDRMDevice *wu_display_get_drm_device(WPEDisplay *display) {
  WuDisplay *self = WU_DISPLAY(display);
  if (self->device_known)
    return self->device;
  self->device_known = 1;
  if (engine.cpu)
    return NULL;
  drmDevicePtr devices[16];
  int count = drmGetDevices2(0, devices, 16);
  for (int i = 0; i < count && !self->device; i++) {
    if (!(devices[i]->available_nodes & (1 << DRM_NODE_RENDER)))
      continue;
    const char *primary =
        (devices[i]->available_nodes & (1 << DRM_NODE_PRIMARY)) ? devices[i]->nodes[DRM_NODE_PRIMARY] : NULL;
    self->device = wpe_drm_device_new(primary, devices[i]->nodes[DRM_NODE_RENDER]);
  }
  if (count > 0)
    drmFreeDevices(devices, count);
  return self->device;
}

static void wu_display_finalize(GObject *object) {
  WuDisplay *self = WU_DISPLAY(object);
  if (self->device)
    wpe_drm_device_unref(self->device);
  G_OBJECT_CLASS(wu_display_parent_class)->finalize(object);
}

static void wu_display_class_init(WuDisplayClass *klass) {
  G_OBJECT_CLASS(klass)->finalize = wu_display_finalize;
  WPEDisplayClass *display_class = WPE_DISPLAY_CLASS(klass);
  display_class->connect = wu_display_connect;
  display_class->create_view = wu_display_create_view;
  display_class->create_toplevel = wu_display_create_toplevel;
  display_class->get_egl_display = wu_display_get_egl_display;
  display_class->get_drm_device = wu_display_get_drm_device;
}

static void wu_display_init(WuDisplay *self) {
  self->device = NULL;
  self->device_known = 0;
}

/* ---- the engine thread ---- */

static void *engine_main(void *data) {
  (void)data;
  GMainContext *ctx = g_main_context_new();
  g_main_context_push_thread_default(ctx);
  GError *error = NULL;
  WPEDisplay *display = WPE_DISPLAY(g_object_new(WU_TYPE_DISPLAY, NULL));
  if (!wpe_display_connect(display, &error)) {
    pthread_mutex_lock(&engine.lock);
    set_err(engine.err, error ? error->message : "cannot connect the display");
    engine.started = -1;
    pthread_cond_broadcast(&engine.cond);
    pthread_mutex_unlock(&engine.lock);
    g_clear_error(&error);
    return NULL;
  }
  GMainLoop *loop = g_main_loop_new(ctx, FALSE);
  pthread_mutex_lock(&engine.lock);
  engine.ctx = ctx;
  engine.display = display;
  engine.sessions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
  engine.started = 1;
  pthread_cond_broadcast(&engine.cond);
  pthread_mutex_unlock(&engine.lock);
  g_main_loop_run(loop);
  return NULL;
}

static void engine_start(void) {
  pthread_t thread;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  if (pthread_create(&thread, &attr, engine_main, NULL) != 0) {
    pthread_mutex_lock(&engine.lock);
    set_err(engine.err, "cannot start the engine thread");
    engine.started = -1;
    pthread_mutex_unlock(&engine.lock);
  }
  pthread_attr_destroy(&attr);
}

static int engine_ready(char *err) {
  pthread_once(&engine.once, engine_start);
  pthread_mutex_lock(&engine.lock);
  while (engine.started == 0)
    pthread_cond_wait(&engine.cond, &engine.lock);
  int ok = engine.started == 1;
  if (!ok)
    set_err(err, engine.err);
  pthread_mutex_unlock(&engine.lock);
  return ok;
}

static void run_cmd(cmd *c);

static gboolean drain_cmds(gpointer data) {
  (void)data;
  pthread_mutex_lock(&engine.lock);
  GQueue cmds = engine.cmds;
  g_queue_init(&engine.cmds);
  engine.scheduled = 0;
  pthread_mutex_unlock(&engine.lock);
  cmd *c;
  while ((c = g_queue_pop_head(&cmds))) {
    run_cmd(c);
    view_unref(c->v);
    g_free(c->s1);
    g_free(c->s2);
    g_free(c);
  }
  return G_SOURCE_REMOVE;
}

static cmd *new_cmd(int op, wu_view *v) {
  cmd *c = g_new0(cmd, 1);
  c->op = op;
  c->v = view_ref(v);
  return c;
}

static void post(cmd *c) {
  pthread_mutex_lock(&engine.lock);
  g_queue_push_tail(&engine.cmds, c);
  int schedule = !engine.scheduled;
  engine.scheduled = 1;
  pthread_mutex_unlock(&engine.lock);
  if (schedule) {
    GSource *source = g_idle_source_new();
    g_source_set_priority(source, G_PRIORITY_DEFAULT);
    g_source_set_callback(source, drain_cmds, NULL, NULL);
    g_source_attach(source, engine.ctx);
    g_source_unref(source);
  }
}

/* Runs *fn* on the engine thread and waits for it. */
typedef struct {
  GSourceFunc fn;
  void *data;
  int done;
} sync_call;

static gboolean run_sync(gpointer data) {
  sync_call *call = data;
  call->fn(call->data);
  pthread_mutex_lock(&engine.lock);
  call->done = 1;
  pthread_cond_broadcast(&engine.cond);
  pthread_mutex_unlock(&engine.lock);
  return G_SOURCE_REMOVE;
}

static void call_sync(GSourceFunc fn, void *data) {
  sync_call call = {fn, data, 0};
  g_main_context_invoke(engine.ctx, run_sync, &call);
  pthread_mutex_lock(&engine.lock);
  while (!call.done)
    pthread_cond_wait(&engine.cond, &engine.lock);
  pthread_mutex_unlock(&engine.lock);
}

/* ---- WebKit signals, on the engine thread ---- */

static void update_history(wu_view *v) {
  int back = webkit_web_view_can_go_back(v->web);
  int forward = webkit_web_view_can_go_forward(v->web);
  pthread_mutex_lock(&v->lock);
  int changed = v->state.can_go_back != back || v->state.can_go_forward != forward;
  v->state.can_go_back = back;
  v->state.can_go_forward = forward;
  pthread_mutex_unlock(&v->lock);
  if (changed)
    push_event(v, EV_HISTORY, back | (forward << 1), 0, 0, NULL, NULL);
}

static void on_title(WebKitWebView *web, GParamSpec *spec, wu_view *v) {
  (void)spec;
  const char *title = webkit_web_view_get_title(web);
  pthread_mutex_lock(&v->lock);
  g_free(v->title);
  v->title = g_strdup(title ? title : "");
  pthread_mutex_unlock(&v->lock);
  push_event(v, EV_TITLE, 0, 0, 0, title ? title : "", NULL);
}

static void on_uri(WebKitWebView *web, GParamSpec *spec, wu_view *v) {
  (void)spec;
  const char *uri = webkit_web_view_get_uri(web);
  pthread_mutex_lock(&v->lock);
  g_free(v->uri);
  v->uri = g_strdup(uri ? uri : "");
  pthread_mutex_unlock(&v->lock);
  push_event(v, EV_URI, 0, 0, 0, uri ? uri : "", NULL);
}

static void on_progress(WebKitWebView *web, GParamSpec *spec, wu_view *v) {
  (void)spec;
  double progress = webkit_web_view_get_estimated_load_progress(web);
  pthread_mutex_lock(&v->lock);
  v->state.progress = progress;
  pthread_mutex_unlock(&v->lock);
  push_event(v, EV_PROGRESS, 0, progress, 0, NULL, NULL);
}

static void on_loading(WebKitWebView *web, GParamSpec *spec, wu_view *v) {
  (void)spec;
  pthread_mutex_lock(&v->lock);
  v->state.loading = webkit_web_view_is_loading(web);
  pthread_mutex_unlock(&v->lock);
}

static void on_load_changed(WebKitWebView *web, WebKitLoadEvent event, wu_view *v) {
  (void)web;
  push_event(v, EV_LOAD, (int)event, 0, 0, NULL, NULL);
}

static gboolean on_load_failed(WebKitWebView *web, WebKitLoadEvent event, char *uri, GError *error, wu_view *v) {
  (void)web;
  push_event(v, EV_LOAD_FAILED, (int)event, 0, 0, uri, error ? error->message : NULL);
  return FALSE;
}

static void on_terminated(WebKitWebView *web, WebKitWebProcessTerminationReason reason, wu_view *v) {
  (void)web;
  push_event(v, EV_CRASHED, (int)reason, 0, 0, NULL, NULL);
}

static void on_close(WebKitWebView *web, wu_view *v) {
  (void)web;
  push_event(v, EV_CLOSE, 0, 0, 0, NULL, NULL);
}

static void on_history(WebKitBackForwardList *list, WebKitBackForwardListItem *added, gpointer removed, wu_view *v) {
  (void)list;
  (void)added;
  (void)removed;
  update_history(v);
}

typedef struct {
  wu_view *v;
  int64_t id;
} script_call;

static void on_script(GObject *object, GAsyncResult *result, gpointer data) {
  script_call *call = data;
  GError *error = NULL;
  JSCValue *value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(object), result, &error);
  if (value) {
    char *json = jsc_value_is_undefined(value) ? NULL : jsc_value_to_json(value, 0);
    JSCException *exception = jsc_context_get_exception(jsc_value_get_context(value));
    if (exception)
      push_event(call->v, EV_SCRIPT, 1, 0, call->id, NULL, jsc_exception_get_message(exception));
    else
      push_event(call->v, EV_SCRIPT, 0, 0, call->id, json ? json : "null", NULL);
    g_free(json);
    g_object_unref(value);
  } else {
    push_event(call->v, EV_SCRIPT, 1, 0, call->id, NULL, error ? error->message : "evaluation failed");
    g_clear_error(&error);
  }
  view_unref(call->v);
  g_free(call);
}

/* ---- creating a view ---- */

typedef struct {
  wu_view *v;
  int width;
  int height;
  double scale;
  const char *data_dir;
  char *err;
} create_args;

static WebKitNetworkSession *session_for(const char *data_dir) {
  if (!data_dir) {
    if (!engine.ephemeral)
      engine.ephemeral = webkit_network_session_new_ephemeral();
    return engine.ephemeral;
  }
  WebKitNetworkSession *session = g_hash_table_lookup(engine.sessions, data_dir);
  if (!session) {
    char *cache = g_build_filename(data_dir, "cache", NULL);
    session = webkit_network_session_new(data_dir, cache);
    g_free(cache);
    g_hash_table_insert(engine.sessions, g_strdup(data_dir), session);
  }
  return session;
}

static gboolean create_view(gpointer data) {
  create_args *args = data;
  wu_view *v = args->v;
  if (!engine.context)
    engine.context = webkit_web_context_new();
  v->web = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", engine.display, "web-context", engine.context,
                                        "network-session", session_for(args->data_dir), NULL));
  v->view = webkit_web_view_get_wpe_view(v->web);
  if (!v->view || !WU_IS_VIEW(v->view)) {
    set_err(args->err, "WebKit made a view of another platform");
    g_clear_object(&v->web);
    v->view = NULL;
    return G_SOURCE_REMOVE;
  }
  WU_VIEW(v->view)->host = view_ref(v);
  v->toplevel = wpe_view_get_toplevel(v->view);
  if (!v->toplevel) {
    v->toplevel = wpe_display_create_toplevel(engine.display, 1);
    wpe_view_set_toplevel(v->view, v->toplevel);
  } else {
    g_object_ref(v->toplevel);
  }
  wpe_toplevel_scale_changed(v->toplevel, args->scale);
  wpe_toplevel_resize(v->toplevel, args->width, args->height);
  wpe_view_map(v->view);

  g_signal_connect(v->web, "notify::title", G_CALLBACK(on_title), v);
  g_signal_connect(v->web, "notify::uri", G_CALLBACK(on_uri), v);
  g_signal_connect(v->web, "notify::estimated-load-progress", G_CALLBACK(on_progress), v);
  g_signal_connect(v->web, "notify::is-loading", G_CALLBACK(on_loading), v);
  g_signal_connect(v->web, "load-changed", G_CALLBACK(on_load_changed), v);
  g_signal_connect(v->web, "load-failed", G_CALLBACK(on_load_failed), v);
  g_signal_connect(v->web, "web-process-terminated", G_CALLBACK(on_terminated), v);
  g_signal_connect(v->web, "close", G_CALLBACK(on_close), v);
  g_signal_connect(webkit_web_view_get_back_forward_list(v->web), "changed", G_CALLBACK(on_history), v);
  return G_SOURCE_REMOVE;
}

/* ---- commands, on the engine thread ---- */

static guint32 now_ms(void) { return (guint32)(g_get_monotonic_time() / 1000); }

static WPEModifiers button_modifier(guint button) {
  switch (button) {
  case 1: return WPE_MODIFIER_POINTER_BUTTON1;
  case 2: return WPE_MODIFIER_POINTER_BUTTON2;
  case 3: return WPE_MODIFIER_POINTER_BUTTON3;
  case 4: return WPE_MODIFIER_POINTER_BUTTON4;
  case 5: return WPE_MODIFIER_POINTER_BUTTON5;
  default: return 0;
  }
}

static void send(wu_view *v, WPEEvent *event) {
  wpe_view_event(v->view, event);
  wpe_event_unref(event);
}

static void pointer_to(wu_view *v, double x, double y, WPEModifiers mods) {
  if (!v->pointer_in) {
    v->pointer_in = 1;
    send(v, wpe_event_pointer_move_new(WPE_EVENT_POINTER_ENTER, v->view, WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                       mods | v->buttons, x, y, 0, 0));
  }
  double dx = x - v->x, dy = y - v->y;
  v->x = x;
  v->y = y;
  send(v, wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, v->view, WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                     mods | v->buttons, x, y, dx, dy));
}

static void key(wu_view *v, WPEEventType type, guint keyval, WPEModifiers mods) {
  guint keycode = 0;
  WPEKeymapEntry *entries = NULL;
  guint n = 0;
  if (wpe_keymap_get_entries_for_keyval(wpe_display_get_keymap(engine.display), keyval, &entries, &n) && n > 0)
    keycode = entries[0].keycode;
  g_free(entries);
  send(v, wpe_event_keyboard_new(type, v->view, WPE_INPUT_SOURCE_KEYBOARD, now_ms(), mods, keycode, keyval));
}

static void close_view(wu_view *v) {
  if (v->web) {
    g_signal_handlers_disconnect_by_data(webkit_web_view_get_back_forward_list(v->web), v);
    g_signal_handlers_disconnect_by_data(v->web, v);
  }
  WPEView *view = v->view;
  if (view)
    WU_VIEW(view)->host = NULL;
  pthread_mutex_lock(&v->lock);
  WPEBuffer *ready = v->ready, *shown = v->shown;
  v->ready = v->shown = NULL;
  pthread_mutex_unlock(&v->lock);
  if (ready) {
    if (view) {
      wpe_view_buffer_rendered(view, ready);
      wpe_view_buffer_released(view, ready);
    }
    g_object_unref(ready);
  }
  if (shown) {
    if (view)
      wpe_view_buffer_released(view, shown);
    g_object_unref(shown);
  }
  g_clear_object(&v->toplevel);
  g_clear_object(&v->web);
  v->view = NULL;
  if (view)
    view_unref(v);
}

static void run_cmd(cmd *c) {
  wu_view *v = c->v;
  if (!v->web) {
    if (c->buf1)
      g_object_unref(c->buf1);
    if (c->buf2)
      g_object_unref(c->buf2);
    return;
  }
  WPEModifiers mods = (WPEModifiers)c->i2;
  switch (c->op) {
  case CMD_LOAD_URI: webkit_web_view_load_uri(v->web, c->s1); break;
  case CMD_LOAD_HTML: webkit_web_view_load_html(v->web, c->s1, c->s2); break;
  case CMD_RELOAD: webkit_web_view_reload(v->web); break;
  case CMD_STOP: webkit_web_view_stop_loading(v->web); break;
  case CMD_BACK: webkit_web_view_go_back(v->web); break;
  case CMD_FORWARD: webkit_web_view_go_forward(v->web); break;
  case CMD_RESIZE:
    if (wpe_toplevel_get_scale(v->toplevel) != c->c)
      wpe_toplevel_scale_changed(v->toplevel, c->c);
    wpe_toplevel_resize(v->toplevel, (int)c->a, (int)c->b);
    break;
  case CMD_POINTER_MOVE: pointer_to(v, c->a, c->b, mods); break;
  case CMD_POINTER_DOWN: {
    guint button = (guint)c->i1;
    pointer_to(v, c->a, c->b, mods);
    v->presses = wpe_view_compute_press_count(v->view, c->a, c->b, button, now_ms());
    v->buttons |= button_modifier(button);
    send(v, wpe_event_pointer_button_new(WPE_EVENT_POINTER_DOWN, v->view, WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                         mods | v->buttons, button, c->a, c->b, v->presses));
    break;
  }
  case CMD_POINTER_UP: {
    guint button = (guint)c->i1;
    pointer_to(v, c->a, c->b, mods);
    v->buttons &= ~button_modifier(button);
    send(v, wpe_event_pointer_button_new(WPE_EVENT_POINTER_UP, v->view, WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                         mods | v->buttons, button, c->a, c->b, 0));
    break;
  }
  case CMD_POINTER_LEAVE:
    if (v->pointer_in) {
      v->pointer_in = 0;
      send(v, wpe_event_pointer_move_new(WPE_EVENT_POINTER_LEAVE, v->view, WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                         mods | v->buttons, v->x, v->y, 0, 0));
    }
    break;
  case CMD_SCROLL:
    pointer_to(v, c->a, c->b, mods);
    /* WPE scrolls up and left for positive deltas; the host gives them towards the end. */
    send(v, wpe_event_scroll_new(v->view, c->i1 ? WPE_INPUT_SOURCE_TOUCHPAD : WPE_INPUT_SOURCE_MOUSE, now_ms(),
                                 mods | v->buttons, -c->c, -c->d, c->i1 != 0, FALSE, c->a, c->b));
    break;
  case CMD_KEY_DOWN: key(v, WPE_EVENT_KEYBOARD_KEY_DOWN, (guint)c->i1, mods); break;
  case CMD_KEY_UP: key(v, WPE_EVENT_KEYBOARD_KEY_UP, (guint)c->i1, mods); break;
  case CMD_FOCUS:
    if (c->i1)
      wpe_view_focus_in(v->view);
    else
      wpe_view_focus_out(v->view);
    break;
  case CMD_EVALUATE: {
    script_call *call = g_new0(script_call, 1);
    call->v = view_ref(v);
    call->id = c->id;
    webkit_web_view_evaluate_javascript(v->web, c->s1, -1, NULL, NULL, NULL, on_script, call);
    break;
  }
  case CMD_PRESENTED:
    if (c->buf2) {
      wpe_view_buffer_released(v->view, c->buf2);
      g_object_unref(c->buf2);
    }
    wpe_view_buffer_rendered(v->view, c->buf1);
    g_object_unref(c->buf1);
    break;
  case CMD_CLOSE: close_view(v); break;
  }
}

/* ---- the host's API ---- */

API void wu_free(void *p) { g_free(p); }

/* Renders on the CPU into shared memory; only before the first view. Returns 0 when it came too late. */
API int32_t wu_set_cpu(int32_t cpu) {
  pthread_mutex_lock(&engine.lock);
  int ok = engine.started == 0;
  if (ok)
    engine.cpu = cpu;
  pthread_mutex_unlock(&engine.lock);
  return ok;
}

API wu_view *wu_view_new(int32_t width, int32_t height, double scale, const char *data_dir, int32_t focused,
                         char *err) {
  if (!engine_ready(err))
    return NULL;
  wu_view *v = g_new0(wu_view, 1);
  v->refs = 1;
  pthread_mutex_init(&v->lock, NULL);
  g_queue_init(&v->events);
  v->title = g_strdup("");
  v->uri = g_strdup("");
  v->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (v->fd < 0) {
    set_err(err, "cannot create an eventfd");
    view_unref(v);
    return NULL;
  }
  create_args args = {v, width, height, scale, data_dir, err};
  call_sync(create_view, &args);
  if (!v->web) {
    close(v->fd);
    view_unref(v);
    return NULL;
  }
  if (focused) {
    cmd *c = new_cmd(CMD_FOCUS, v);
    c->i1 = 1;
    post(c);
  }
  return v;
}

API int32_t wu_view_fd(wu_view *v) { return v->fd; }

API void wu_view_close(wu_view *v) {
  pthread_mutex_lock(&v->lock);
  v->closed = 1;
  pthread_mutex_unlock(&v->lock);
  post(new_cmd(CMD_CLOSE, v));
  view_unref(v);
}

static void post_text(wu_view *v, int op, const char *s1, const char *s2) {
  cmd *c = new_cmd(op, v);
  c->s1 = g_strdup(s1);
  c->s2 = g_strdup(s2);
  post(c);
}

API void wu_view_load_uri(wu_view *v, const char *uri) { post_text(v, CMD_LOAD_URI, uri, NULL); }
API void wu_view_load_html(wu_view *v, const char *html, const char *base) {
  post_text(v, CMD_LOAD_HTML, html, base);
}
API void wu_view_reload(wu_view *v) { post(new_cmd(CMD_RELOAD, v)); }
API void wu_view_stop(wu_view *v) { post(new_cmd(CMD_STOP, v)); }
API void wu_view_go_back(wu_view *v) { post(new_cmd(CMD_BACK, v)); }
API void wu_view_go_forward(wu_view *v) { post(new_cmd(CMD_FORWARD, v)); }

API void wu_view_resize(wu_view *v, int32_t width, int32_t height, double scale) {
  cmd *c = new_cmd(CMD_RESIZE, v);
  c->a = width;
  c->b = height;
  c->c = scale;
  post(c);
}

static void post_pointer(wu_view *v, int op, double x, double y, int32_t button, int32_t mods) {
  cmd *c = new_cmd(op, v);
  c->a = x;
  c->b = y;
  c->i1 = button;
  c->i2 = mods;
  post(c);
}

API void wu_view_pointer_move(wu_view *v, double x, double y, int32_t mods) {
  post_pointer(v, CMD_POINTER_MOVE, x, y, 0, mods);
}
API void wu_view_pointer_down(wu_view *v, double x, double y, int32_t button, int32_t mods) {
  post_pointer(v, CMD_POINTER_DOWN, x, y, button, mods);
}
API void wu_view_pointer_up(wu_view *v, double x, double y, int32_t button, int32_t mods) {
  post_pointer(v, CMD_POINTER_UP, x, y, button, mods);
}
API void wu_view_pointer_leave(wu_view *v, int32_t mods) { post_pointer(v, CMD_POINTER_LEAVE, 0, 0, 0, mods); }

API void wu_view_scroll(wu_view *v, double x, double y, double dx, double dy, int32_t precise, int32_t mods) {
  cmd *c = new_cmd(CMD_SCROLL, v);
  c->a = x;
  c->b = y;
  c->c = dx;
  c->d = dy;
  c->i1 = precise;
  c->i2 = mods;
  post(c);
}

API void wu_view_key(wu_view *v, int32_t down, uint32_t keyval, int32_t mods) {
  cmd *c = new_cmd(down ? CMD_KEY_DOWN : CMD_KEY_UP, v);
  c->i1 = (int32_t)keyval;
  c->i2 = mods;
  post(c);
}

API void wu_view_focus(wu_view *v, int32_t focused) {
  cmd *c = new_cmd(CMD_FOCUS, v);
  c->i1 = focused;
  post(c);
}

API void wu_view_evaluate(wu_view *v, const char *script, int64_t id) {
  cmd *c = new_cmd(CMD_EVALUATE, v);
  c->s1 = g_strdup(script);
  c->id = id;
  post(c);
}

API void wu_view_state(wu_view *v, wu_state *state) {
  pthread_mutex_lock(&v->lock);
  *state = v->state;
  pthread_mutex_unlock(&v->lock);
}

API char *wu_view_title(wu_view *v) {
  pthread_mutex_lock(&v->lock);
  char *title = g_strdup(v->title);
  pthread_mutex_unlock(&v->lock);
  return title;
}

API char *wu_view_uri(wu_view *v) {
  pthread_mutex_lock(&v->lock);
  char *uri = g_strdup(v->uri);
  pthread_mutex_unlock(&v->lock);
  return uri;
}

/* Pops the oldest event into *ev*; its strings are the caller's to free with wu_free. Returns 0 with none. */
API int32_t wu_view_next_event(wu_view *v, wu_event *ev) {
  pthread_mutex_lock(&v->lock);
  wu_event *head = g_queue_pop_head(&v->events);
  pthread_mutex_unlock(&v->lock);
  if (!head)
    return 0;
  *ev = *head;
  g_free(head);
  return 1;
}

/* Takes the newest rendered frame into *frame*, which stays valid until the next frame is taken or the view
 * closes. Returns 0 when no new frame was rendered. */
API int32_t wu_view_frame(wu_view *v, wu_frame *frame) {
  pthread_mutex_lock(&v->lock);
  WPEBuffer *buffer = v->ready;
  if (!buffer || v->closed) {
    pthread_mutex_unlock(&v->lock);
    return 0;
  }
  v->ready = NULL;
  WPEBuffer *old = v->shown;
  v->shown = buffer;
  frame->damage_count = v->ready_damage;
  if (v->ready_damage > 0)
    memcpy(frame->damage, v->damage, sizeof(int32_t) * 4 * (size_t)v->ready_damage);
  pthread_mutex_unlock(&v->lock);

  frame->width = wpe_buffer_get_width(buffer);
  frame->height = wpe_buffer_get_height(buffer);
  frame->pixels = NULL;
  frame->size = 0;
  frame->planes = 0;
  frame->modifier = 0;
  if (WPE_IS_BUFFER_DMA_BUF(buffer)) {
    WPEBufferDMABuf *dmabuf = WPE_BUFFER_DMA_BUF(buffer);
    frame->kind = FRAME_DMABUF;
    frame->fourcc = wpe_buffer_dma_buf_get_format(dmabuf);
    frame->modifier = wpe_buffer_dma_buf_get_modifier(dmabuf);
    guint32 planes = wpe_buffer_dma_buf_get_n_planes(dmabuf);
    frame->planes = (int32_t)(planes > 4 ? 4 : planes);
    for (int32_t i = 0; i < frame->planes; i++) {
      frame->fd[i] = wpe_buffer_dma_buf_get_fd(dmabuf, (guint32)i);
      frame->offset[i] = wpe_buffer_dma_buf_get_offset(dmabuf, (guint32)i);
      frame->stride[i] = wpe_buffer_dma_buf_get_stride(dmabuf, (guint32)i);
    }
  } else if (WPE_IS_BUFFER_SHM(buffer)) {
    WPEBufferSHM *shm = WPE_BUFFER_SHM(buffer);
    gsize size = 0;
    frame->kind = FRAME_PIXELS;
    frame->fourcc = DRM_FORMAT_ARGB8888;
    frame->planes = 1;
    frame->fd[0] = -1;
    frame->offset[0] = 0;
    frame->stride[0] = wpe_buffer_shm_get_stride(shm);
    frame->pixels = g_bytes_get_data(wpe_buffer_shm_get_data(shm), &size);
    frame->size = size;
  } else {
    frame->kind = FRAME_NONE;
  }

  cmd *c = new_cmd(CMD_PRESENTED, v);
  c->buf1 = g_object_ref(buffer);
  c->buf2 = old;
  post(c);
  return frame->kind != FRAME_NONE;
}
