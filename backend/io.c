#include <fcntl.h>
#include <gio/gunixsocketaddress.h>
#include <glib-unix.h>
#include <libsoup/soup.h>
#include <linux/input.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint64_t aq_now(void) { return g_get_monotonic_time() / 1000; }

// Only GLib callbacks touch this queue. Blood consumes one event at a time.
typedef struct {
  uint64_t generation;
  char *kind;
  GBytes *data;
  GSocketConnection *client;
} Event;
static GQueue queue = G_QUEUE_INIT;
static Event *current;
static SoupSession *session;
static SoupWebsocketConnection *ws;
static GCancellable *connecting;
static GSubprocess *capture, *job;
static uint64_t active;
static char *helper;
static int inputs[64];
static unsigned keycode = 193;

static void emit(uint64_t id, const char *kind, GBytes *data,
                 GSocketConnection *client) {
  Event *e = g_new0(Event, 1);
  e->generation = id;
  e->kind = g_strdup(kind);
  e->data = data ? g_bytes_ref(data) : g_bytes_new(NULL, 0);
  e->client = client;
  g_queue_push_tail(&queue, e);
}
static void push(uint64_t id, const char *kind, const void *data, size_t len) {
  GBytes *b = g_bytes_new(data, len);
  emit(id, kind, b, NULL);
  g_bytes_unref(b);
}
static gboolean tick(gpointer unused) {
  (void)unused;
  if (g_queue_is_empty(&queue))
    push(0, "tick", NULL, 0);
  return G_SOURCE_CONTINUE;
}
uint64_t aq_next(void) {
  if (current) {
    g_clear_object(&current->client);
    g_bytes_unref(current->data);
    g_free(current->kind);
    g_free(current);
  }
  while (g_queue_is_empty(&queue))
    g_main_context_iteration(NULL, TRUE);
  current = g_queue_pop_head(&queue);
  return g_bytes_get_size(current->data);
}
uint64_t aq_id(void) { return current->generation; }
uint64_t aq_read(uint8_t *kind, size_t cap, uint8_t *data, size_t len) {
  size_t n = strlen(current->kind);
  if (n > cap || len != g_bytes_get_size(current->data))
    return 0;
  memcpy(kind, current->kind, n);
  if (len)
    memcpy(data, g_bytes_get_data(current->data, NULL), len);
  return n;
}

static GSocketAddress *address(void) {
  const char *p = g_getenv("AQUA_VOICE_SOCKET");
  g_autofree char *path =
      p ? g_strdup(p)
        : g_build_filename(g_get_user_runtime_dir(), "aqua-voice.sock", NULL);
  return g_unix_socket_address_new(path);
}
int32_t aq_client(const uint8_t *cmd, size_t len) {
  g_autoptr(GSocketClient) client = g_socket_client_new();
  g_socket_client_set_timeout(client, 5);
  g_autoptr(GSocketAddress) addr = address();
  g_autoptr(GSocketConnection) conn =
      g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), NULL, NULL);
  if (!conn || !g_output_stream_write_all(
                   g_io_stream_get_output_stream(G_IO_STREAM(conn)), cmd, len,
                   NULL, NULL, NULL))
    return 1;
  g_socket_shutdown(g_socket_connection_get_socket(conn), FALSE, TRUE, NULL);
  GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
  g_autoptr(GByteArray) reply = g_byte_array_new();
  guint8 buf[8192];
  gssize n;
  while ((n = g_input_stream_read(in, buf, sizeof buf, NULL, NULL)) > 0)
    g_byte_array_append(reply, buf, n);
  if (n < 0 || !reply->len)
    return 1;
  fwrite(reply->data, 1, reply->len, stdout);
  putchar('\n');
  return reply->len >= 10 && memcmp(reply->data, "{\"ok\":true", 10) == 0 ? 0
                                                                          : 1;
}
static void received(GObject *in, GAsyncResult *res, gpointer conn) {
  GBytes *b = g_input_stream_read_bytes_finish(G_INPUT_STREAM(in), res, NULL);
  if (b && g_bytes_get_size(b))
    emit(0, "command", b, conn);
  else
    g_object_unref(conn);
  if (b)
    g_bytes_unref(b);
}
static gboolean incoming(GSocketService *srv, GSocketConnection *conn,
                         GObject *src, gpointer ctx) {
  (void)srv;
  (void)src;
  (void)ctx;
  g_socket_set_timeout(g_socket_connection_get_socket(conn), 3);
  g_input_stream_read_bytes_async(
      g_io_stream_get_input_stream(G_IO_STREAM(conn)), 256, G_PRIORITY_DEFAULT,
      NULL, received, g_object_ref(conn));
  return TRUE;
}
static void written(GObject *out, GAsyncResult *res, gpointer data) {
  g_output_stream_write_all_finish(G_OUTPUT_STREAM(out), res, NULL, NULL);
  Event *e = data;
  g_object_unref(e->client);
  g_bytes_unref(e->data);
  g_free(e);
}
void aq_reply(const uint8_t *data, size_t n) {
  Event *e = g_new0(Event, 1);
  e->client = g_object_ref(current->client);
  e->data = g_bytes_new(data, n);
  g_output_stream_write_all_async(
      g_io_stream_get_output_stream(G_IO_STREAM(e->client)),
      g_bytes_get_data(e->data, NULL), n, G_PRIORITY_DEFAULT, NULL, written, e);
}

// Discard all but shortcut, modifier and Escape events before crossing the FFI.
static gboolean key(int fd, GIOCondition flags, gpointer ctx) {
  struct input_event ev;
  ssize_t n;
  while ((n = read(fd, &ev, sizeof ev)) == sizeof ev) {
    if (ev.type != EV_KEY || ev.value == 2)
      continue;
    if (ev.code != keycode && ev.code != 1 && ev.code != 29 && ev.code != 97 &&
        ev.code != 42 && ev.code != 54 && ev.code != 56 && ev.code != 100 &&
        ev.code != 58 && ev.code != 125 && ev.code != 126)
      continue;
    uint8_t pair[] = {ev.code, ev.value};
    push(0, "key", pair, 2);
  }
  if ((flags & (G_IO_HUP | G_IO_ERR)) || n == 0 ||
      (n < 0 && errno != EAGAIN && errno != EINTR)) {
    close(fd);
    *(int *)ctx = -1;
    push(0, "unplug", NULL, 0);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
uint64_t aq_scan(uint64_t code) {
  keycode = code;
  if (g_getenv("AQUA_DISABLE_INPUT"))
    return 0;
  int count = 0;
  for (int i = 0; i < 64; i++) {
    if (inputs[i] < 0) {
      char path[64];
      snprintf(path, sizeof path, "/dev/input/event%d", i);
      int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd < 0)
        continue;
      inputs[i] = fd;
      g_unix_fd_add(fd, G_IO_IN | G_IO_ERR | G_IO_HUP, key, &inputs[i]);
    }
    count++;
  }
  return count;
}
// Preferences are written by atomic rename. Coalesce the resulting events.
static guint pending_refresh;
static gboolean refresh(gpointer unused) {
  (void)unused;
  pending_refresh = 0;
  push(0, "changed", NULL, 0);
  return G_SOURCE_REMOVE;
}
static void changed(GFileMonitor *watch, GFile *file, GFile *other,
                    GFileMonitorEvent event, gpointer unused) {
  (void)watch;
  (void)file;
  (void)other;
  (void)event;
  (void)unused;
  if (!pending_refresh)
    pending_refresh = g_timeout_add(100, refresh, NULL);
}
static void monitor(const char *variable, const char *name) {
  g_autofree char *path =
      g_build_filename(g_get_home_dir(), ".config", "aqua-voice", name, NULL);
  g_autoptr(GFile) file =
      g_file_new_for_path(g_getenv(variable) ? g_getenv(variable) : path);
  GFileMonitor *watch =
      g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, NULL);
  if (watch)
    g_signal_connect(watch, "changed", G_CALLBACK(changed), NULL);
}

void aq_trace(const uint8_t *event, size_t n, uint64_t ms) {
  fprintf(stderr, "[aqua] %.*s {\"elapsedMs\":%llu}\n", (int)n, event,
          (unsigned long long)ms);
}
int32_t aq_init(void) {
  signal(SIGPIPE, SIG_IGN);
  umask(0077);
  for (int i = 0; i < 64; i++)
    inputs[i] = -1;
  g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
  if (!exe)
    return 1;
  helper = g_strdup(exe);
  session = soup_session_new();
  g_autoptr(GSocketAddress) addr = address();
  const char *path =
      g_unix_socket_address_get_path(G_UNIX_SOCKET_ADDRESS(addr));
  struct stat st;
  if (lstat(path, &st) == 0) {
    if (!S_ISSOCK(st.st_mode) || st.st_uid != getuid())
      return 1;
    g_autoptr(GSocketClient) probe = g_socket_client_new();
    g_autoptr(GSocketConnection) existing =
        g_socket_client_connect(probe, G_SOCKET_CONNECTABLE(addr), NULL, NULL);
    if (existing || unlink(path))
      return 1;
  }
  GSocketService *server = g_socket_service_new();
  if (!g_socket_listener_add_address(
          G_SOCKET_LISTENER(server), addr, G_SOCKET_TYPE_STREAM,
          G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, NULL))
    return 1;
  g_signal_connect(server, "incoming", G_CALLBACK(incoming), NULL);
  g_socket_service_start(server);
  monitor("AQUA_SETTINGS_PATH", "settings.json");
  monitor("AQUA_HOTKEY_PATH", "hotkey.json");
  g_timeout_add(50, tick, NULL);
  return 0;
}

typedef struct {
  uint64_t id;
  char *name;
} Job;
static void finished(GObject *obj, GAsyncResult *result, gpointer ctx) {
  Job *j = ctx;
  GSubprocess *proc = G_SUBPROCESS(obj);
  GBytes *out = NULL;
  gboolean ok =
      g_subprocess_communicate_finish(proc, result, &out, NULL, NULL) &&
      g_subprocess_get_successful(proc);
  if (job == proc)
    g_clear_object(&job);
  emit(j->id, j->name, ok ? out : NULL, NULL);
  if (out)
    g_bytes_unref(out);
  g_free(j->name);
  g_free(j);
}
void aq_task(uint64_t id, const uint8_t *name, size_t n, const uint8_t *input,
             size_t len) {
  g_autofree char *op = g_strndup((const char *)name, n);
  GSubprocess *proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                           G_SUBPROCESS_FLAGS_STDOUT_PIPE,
                                       NULL, helper, "--worker", op, NULL);
  if (!proc) {
    push(id, op, NULL, 0);
    return;
  }
  if (id) {
    g_clear_object(&job);
    job = g_object_ref(proc);
  }
  Job *j = g_new(Job, 1);
  j->id = id;
  j->name = g_strdup(op);
  GBytes *b = g_bytes_new(input, len);
  g_subprocess_communicate_async(proc, b, NULL, finished, j);
  g_bytes_unref(b);
  g_object_unref(proc);
}
static void pcm(GObject *in, GAsyncResult *result, gpointer ctx) {
  uint64_t id = (uintptr_t)ctx;
  g_autoptr(GBytes) bytes =
      g_input_stream_read_bytes_finish(G_INPUT_STREAM(in), result, NULL);
  if (!capture || id != active)
    return;
  if (!bytes || !g_bytes_get_size(bytes)) {
    g_clear_object(&capture);
    push(id, "drained", NULL, 0);
    return;
  }
  emit(id, "audio", bytes, NULL);
  g_input_stream_read_bytes_async(G_INPUT_STREAM(in), 16384, G_PRIORITY_DEFAULT,
                                  NULL, pcm, ctx);
}
void aq_record(uint64_t id, const uint8_t *target, size_t n) {
  active = id;
  g_autofree char *device = n ? g_strndup((const char *)target, n) : NULL;
  capture = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE, NULL, "pw-record",
                             "--raw", "--rate", "16000", "--channels", "1",
                             "--format", "s16", n ? "--target" : "-", device,
                             n ? "-" : NULL, NULL);
  if (!capture) {
    push(id, "drained", NULL, 0);
    return;
  }
  g_input_stream_read_bytes_async(g_subprocess_get_stdout_pipe(capture), 16384,
                                  G_PRIORITY_DEFAULT, NULL, pcm,
                                  (gpointer)(uintptr_t)id);
}
void aq_stop(void) {
  if (capture)
    g_subprocess_send_signal(capture, SIGINT);
}
static void message(SoupWebsocketConnection *conn, gint type, GBytes *data,
                    gpointer ctx) {
  if (conn == ws && type == SOUP_WEBSOCKET_DATA_TEXT)
    emit((uintptr_t)ctx, "message", data, NULL);
}
static void closed(SoupWebsocketConnection *conn, gpointer ctx) {
  if (conn == ws) {
    g_clear_object(&ws);
    push((uintptr_t)ctx, "disconnected", NULL, 0);
  }
}
static void connected(GObject *src, GAsyncResult *result, gpointer ctx) {
  SoupWebsocketConnection *conn =
      soup_session_websocket_connect_finish(SOUP_SESSION(src), result, NULL);
  if (active != (uintptr_t)ctx || !connecting) {
    g_clear_object(&conn);
    return;
  }
  g_clear_object(&connecting);
  if (!conn) {
    push(active, "disconnected", NULL, 0);
    return;
  }
  ws = conn;
  soup_websocket_connection_set_max_incoming_payload_size(ws, 8 * 1024 * 1024);
  g_signal_connect(ws, "message", G_CALLBACK(message), ctx);
  g_signal_connect(ws, "closed", G_CALLBACK(closed), ctx);
  push(active, "open", NULL, 0);
}
void aq_connect(uint64_t id, const uint8_t *token, size_t len) {
  g_autoptr(SoupMessage) msg =
      soup_message_new("GET", "wss://realtime.aquavoice.com");
  soup_message_add_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
  g_autofree char *header = g_strdup_printf("Bearer %.*s", (int)len, token);
  soup_message_headers_replace(soup_message_get_request_headers(msg),
                               "Authorization", header);
  connecting = g_cancellable_new();
  soup_session_websocket_connect_async(session, msg, NULL, NULL,
                                       G_PRIORITY_DEFAULT, connecting,
                                       connected, (gpointer)(uintptr_t)id);
}
int32_t aq_send(const uint8_t *data, size_t n, int32_t binary) {
  if (!ws ||
      soup_websocket_connection_get_state(ws) != SOUP_WEBSOCKET_STATE_OPEN)
    return 0;
  g_autoptr(GBytes) bytes = g_bytes_new(data, n);
  soup_websocket_connection_send_message(
      ws, binary ? SOUP_WEBSOCKET_DATA_BINARY : SOUP_WEBSOCKET_DATA_TEXT,
      bytes);
  return 1;
}
static gboolean expire(gpointer socket) {
  SoupWebsocketConnection *conn = socket;
  if (soup_websocket_connection_get_state(conn) == SOUP_WEBSOCKET_STATE_OPEN)
    soup_websocket_connection_close(conn, 1000, NULL);
  return G_SOURCE_REMOVE;
}
void aq_disconnect(int32_t recover) {
  if (connecting) {
    g_cancellable_cancel(connecting);
    g_clear_object(&connecting);
  }
  if (!ws)
    return;
  if (recover &&
      soup_websocket_connection_get_state(ws) == SOUP_WEBSOCKET_STATE_OPEN)
    soup_websocket_connection_close(ws, 4003, "recovery requested");
  g_timeout_add_full(G_PRIORITY_DEFAULT, 5000, expire, ws, g_object_unref);
  ws = NULL;
}
void aq_reset(void) {
  active = 0;
  if (capture) {
    g_subprocess_force_exit(capture);
    g_clear_object(&capture);
  }
  if (job) {
    g_subprocess_force_exit(job);
    g_clear_object(&job);
  }
  aq_disconnect(0);
}
