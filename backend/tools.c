// Synchronous adapters used only by short-lived Blood commands, never the event
// loop.
#include <fcntl.h>
#include <libsoup/soup.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static GBytes *output;
static int64_t result(GBytes *bytes) {
  g_clear_pointer(&output, g_bytes_unref);
  output = bytes;
  return bytes ? (int64_t)g_bytes_get_size(bytes) : -1;
}
static int64_t string_result(const char *s) {
  return result(s ? g_bytes_new(s, strlen(s)) : NULL);
}
void aq_copy(uint8_t *dst, size_t n) {
  if (output && n && n == g_bytes_get_size(output))
    memcpy(dst, g_bytes_get_data(output, NULL), n);
  g_clear_pointer(&output, g_bytes_unref);
}
static int64_t run(const char *cmd, const uint8_t *input, size_t n) {
  // Only constant argv templates are parsed. User values travel on stdin.
  g_auto(GStrv) argv = NULL;
  if (!g_shell_parse_argv(cmd, NULL, &argv, NULL))
    return -1;
  if (g_str_has_prefix(argv[0], "./")) {
    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (!exe)
      return -1;
    g_autofree char *base = g_path_get_dirname(exe);
    char *name = g_build_filename(base, argv[0] + 2, NULL);
    g_free(argv[0]);
    argv[0] = name;
  }
  gboolean detach = !strcmp(argv[0], "wl-copy") || !strcmp(argv[0], "xdg-open");
  g_autoptr(GSubprocess) proc =
      g_subprocess_newv((const char *const *)argv,
                        G_SUBPROCESS_FLAGS_STDIN_PIPE |
                            (detach ? G_SUBPROCESS_FLAGS_STDOUT_SILENCE
                                    : G_SUBPROCESS_FLAGS_STDOUT_PIPE) |
                            G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                        NULL);
  if (!proc)
    return -1;
  g_autoptr(GBytes) in = g_bytes_new(input, n);
  g_autoptr(GBytes) out = NULL;
  if (!g_subprocess_communicate(proc, in, NULL, detach ? NULL : &out, NULL,
                                NULL) ||
      (!g_subprocess_get_successful(proc) &&
       strcmp(cmd, "./aqua-hotkey-capture")))
    return -1;
  return detach ? string_result("") : result(g_steal_pointer(&out));
}
int64_t aq_op(const uint8_t *op, size_t olen, const uint8_t *arg, size_t alen,
              const uint8_t *data, size_t n) {
  g_autofree char *name = g_strndup((const char *)op, olen);
  g_autofree char *a = alen ? g_strndup((const char *)arg, alen) : g_strdup("");
  if (strlen(a) != alen)
    return -1;
  if (!strcmp(name, "run"))
    return run(a, data, n);
  if (!strcmp(name, "env"))
    return string_result(g_getenv(a));
  if (!strcmp(name, "uuid")) {
    g_autofree char *id = g_uuid_string_random();
    return string_result(id);
  }
  if (!strcmp(name, "date")) {
    g_autoptr(GDateTime) now = g_date_time_new_now_utc();
    g_autofree char *iso = g_date_time_format_iso8601(now);
    return string_result(iso);
  }
  if (!strcmp(name, "decode")) {
    g_autofree char *s = g_uri_unescape_string(a, NULL);
    return string_result(s);
  }
  if (!strcmp(name, "exists"))
    return string_result(g_file_test(a, G_FILE_TEST_EXISTS) ? "yes" : "no");
  if (!strcmp(name, "read")) {
    char *s = NULL;
    gsize len = 0;
    if (!g_file_get_contents(a, &s, &len, NULL))
      return -1;
    return result(g_bytes_new_take(s, len));
  }
  if (!strcmp(name, "write") || !strcmp(name, "create") ||
      !strcmp(name, "lock")) {
    g_autofree char *dir = g_path_get_dirname(a);
    if (g_mkdir_with_parents(dir, 0700))
      return -1;
    if (!strcmp(name, "lock")) {
      int fd = open(a, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (fd < 0 || flock(fd, LOCK_EX))
        return -1;
      return string_result(""); // Released when this command exits.
    }
    if (!strcmp(name, "create")) {
      int fd = open(a, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (fd < 0)
        return -1;
      ssize_t written = write(fd, data, n);
      if (close(fd) || written != (ssize_t)n) {
        unlink(a);
        return -1;
      }
      return string_result("");
    }
    return g_file_set_contents_full(a, n ? (const char *)data : "", n,
                                    G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL)
               ? string_result("")
               : -1;
  }
  return -1;
}
void aq_sleep(uint64_t ms) { g_usleep(ms * 1000); }

int64_t aq_http(const uint8_t *method, size_t ml, const uint8_t *url, size_t ul,
                const uint8_t *token, size_t tl, const uint8_t *body, size_t n,
                const uint8_t *language, size_t ll, const uint8_t *sid,
                size_t sl) {
  if (!tl || tl > 8192 || memchr(token, 0, tl) || memchr(token, '\r', tl) ||
      memchr(token, '\n', tl))
    return -1;
  g_autofree char *m = g_strndup((const char *)method, ml);
  g_autofree char *uri = g_strndup((const char *)url, ul);
  g_autoptr(SoupSession) client = soup_session_new();
  soup_session_set_timeout(client, ll ? 90 : 15);
  g_autoptr(SoupMessage) msg = NULL;
  if (ll) {
    g_autoptr(SoupMultipart) form = soup_multipart_new("multipart/form-data");
    g_autoptr(GBytes) audio = g_bytes_new(body, n);
    soup_multipart_append_form_file(form, "audio", "recording.wav", "audio/wav",
                                    audio);
    g_autofree char *lang = g_strndup((const char *)language, ll);
    soup_multipart_append_form_string(form, "language", lang);
    soup_multipart_append_form_string(form, "origin", "websocket_fallback");
    if (sl) {
      g_autofree char *id = g_strndup((const char *)sid, sl);
      soup_multipart_append_form_string(form, "sessionId", id);
    }
    msg = soup_message_new_from_multipart(uri, form);
  } else {
    msg = soup_message_new(m, uri);
    if (!msg)
      return -1;
    if (n) {
      g_autoptr(GBytes) bytes = g_bytes_new(body, n);
      soup_message_set_request_body_from_bytes(msg, "application/json", bytes);
    }
  }
  if (!msg)
    return -1;
  soup_message_add_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
  g_autofree char *header = g_strdup_printf("Bearer %.*s", (int)tl, token);
  soup_message_headers_replace(soup_message_get_request_headers(msg),
                               "Authorization", header);
  g_autoptr(GBytes) bytes = soup_session_send_and_read(client, msg, NULL, NULL);
  unsigned status = soup_message_get_status(msg);
  if (status == 401 || status == 403)
    return -2;
  if (!bytes || !SOUP_STATUS_IS_SUCCESSFUL(status))
    return -1;
  if (!strcmp(m, "HEAD")) {
    const char *v =
        soup_message_headers_get_one(soup_message_get_response_headers(msg),
                                     "X-Transcript-Customizations-Revision");
    return string_result(v ? v : "");
  }
  return result(g_steal_pointer(&bytes));
}

// The private worker may return the keyring value only to its native parent.
int32_t aq_worker(void) {
  struct stat parent, self, pipe;
  char exe[64];
  snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getppid());
  return stat(exe, &parent) == 0 && stat("/proc/self/exe", &self) == 0 &&
         parent.st_ino == self.st_ino && parent.st_dev == self.st_dev &&
         fstat(STDOUT_FILENO, &pipe) == 0 &&
         (S_ISFIFO(pipe.st_mode) || S_ISSOCK(pipe.st_mode));
}
