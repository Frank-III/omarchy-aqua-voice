#include <gio/gdesktopappinfo.h>
#include <stdio.h>
static gboolean done(gpointer data) {
  g_main_loop_quit(data);
  return G_SOURCE_REMOVE;
}
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  char uri[8500];
  if (!fgets(uri, sizeof(uri), stdin))
    return 3;
  GDesktopAppInfo *app = g_desktop_app_info_new_from_filename(argv[1]);
  if (!app)
    return 4;
  GList *uris = g_list_append(NULL, uri);
  GError *error = NULL;
  gboolean ok = g_app_info_launch_uris(G_APP_INFO(app), uris, NULL, &error);
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(500, done, loop);
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
  g_list_free(uris);
  g_object_unref(app);
  if (error)
    g_error_free(error);
  return ok ? 0 : 5;
}