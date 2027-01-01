/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gnome-network-displays-config.h"
#include "nd-go-client.h"
#include <json-glib/json-glib.h>
#include <string.h>
#include <unistd.h>

#define MAX_LINE (256 * 1024)
#define MAX_QUEUE 16
#define HELLO "{\"v\":1,\"id\":\"1\",\"op\":\"hello\",\"features\":[\"files\",\"desktop\"]}"

enum { READY, MESSAGE, CLOSED, N_SIGNALS };
static guint signals[N_SIGNALS];

struct _NdGoClient
{
  GObject parent_instance;
  gchar *path;
  gint desktop_fd;
  gboolean desktop;
  gboolean receiver;
  GSubprocess *child;
  GCancellable *io;
  GCancellable *writes;
  GString *line;
  GQueue queue;
  guint deadline;
  guint cancellation;
  gint64 next_progress;
  const gchar *reason;
  gboolean started;
  gboolean ready;
  gboolean writing;
  gboolean closed;
};

G_DEFINE_TYPE (NdGoClient, nd_go_client, G_TYPE_OBJECT)

static void read_pipe (NdGoClient *self, GInputStream *stream);
static void write_next (NdGoClient *self);

static void
remove_source (guint *id)
{
  if (*id)
    {
      g_source_remove (*id);
      *id = 0;
    }
}

static void
finish (NdGoClient *self, const gchar *reason)
{
  if (self->closed)
    return;
  self->closed = TRUE;
  if (self->desktop_fd >= 0)
    {
      close (self->desktop_fd);
      self->desktop_fd = -1;
    }
  remove_source (&self->deadline);
  remove_source (&self->cancellation);
  g_cancellable_cancel (self->io);
  g_cancellable_cancel (self->writes);
  g_clear_object (&self->child);
  g_signal_emit (self, signals[CLOSED], 0, reason);
}

static gboolean
force_exit (gpointer data)
{
  NdGoClient *self = data;
  self->deadline = 0;
  g_subprocess_force_exit (self->child);
  return G_SOURCE_REMOVE;
}

static void
shutdown_client (NdGoClient *self, const gchar *reason)
{
  if (self->reason || self->closed)
    return;
  self->reason = reason;
  remove_source (&self->deadline);
  if (!self->child)
    {
      finish (self, reason);
      return;
    }

  /* EOF tells the helper to release its transports. If a write is in flight,
   * its callback closes stdin. Keep the output drains running until exit. */
  self->deadline = g_timeout_add (3000, force_exit, self);
  if (self->writing)
    g_cancellable_cancel (self->writes);
  else
    g_output_stream_close_async (g_subprocess_get_stdin_pipe (self->child),
                                 G_PRIORITY_DEFAULT, NULL, NULL, NULL);
}

static gboolean
hello_timeout (gpointer data)
{
  NdGoClient *self = data;
  self->deadline = 0;
  shutdown_client (self, "hello-timeout");
  return G_SOURCE_REMOVE;
}

static gboolean
cancelled (GCancellable *cancellable, gpointer data)
{
  NdGoClient *self = data;
  self->cancellation = 0;
  nd_go_client_stop (self);
  return G_SOURCE_REMOVE;
}

static void
child_exited (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(NdGoClient) self = data;
  gboolean waited = g_subprocess_wait_finish (G_SUBPROCESS (object), result, NULL);
  finish (self, self->reason ? self->reason :
          (waited && g_subprocess_get_successful (G_SUBPROCESS (object)) ? "eof" : "helper-exited"));
}

static JsonObject *
parse_frame (JsonParser *parser, const gchar *text, gsize len)
{
  if (!len || len > MAX_LINE || !g_utf8_validate (text, len, NULL) ||
      memchr (text, '\r', len) || memchr (text, '\n', len))
    return NULL;
#if JSON_CHECK_VERSION(1, 10, 0)
  json_parser_set_strict (parser, TRUE);
#endif
  if (!json_parser_load_from_data (parser, text, len, NULL))
    return NULL;
  JsonNode *root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return NULL;
  JsonObject *obj = json_node_get_object (root);
  JsonNode *v = json_object_get_member (obj, "v");
  if (!v || json_node_get_value_type (v) != G_TYPE_INT64 || json_node_get_int (v) != 1)
    return NULL;
  return obj;
}

static const char *
string_member (JsonObject *obj, const gchar *name)
{
  JsonNode *node = json_object_get_member (obj, name);
  if (!node || json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;
  const char *s = json_node_get_string (node);
  return s && *s ? s : NULL;
}

static gboolean
supports_feature (JsonObject *obj, const char *name)
{
  JsonNode *features = json_object_get_member (obj, "features");
  if (!features || !JSON_NODE_HOLDS_ARRAY (features))
    return FALSE;
  JsonArray *array = json_node_get_array (features);
  for (guint i = 0; i < json_array_get_length (array); i++)
    {
      JsonNode *feature = json_array_get_element (array, i);
      if (json_node_get_value_type (feature) == G_TYPE_STRING &&
          g_strcmp0 (json_node_get_string (feature), name) == 0)
        return TRUE;
    }
  return FALSE;
}

static void
handle_frame (NdGoClient *self)
{
  g_autoptr(JsonParser) parser = json_parser_new ();
  JsonObject *obj = parse_frame (parser, self->line->str, self->line->len);
  if (!obj)
    {
      shutdown_client (self, "invalid-frame");
      return;
    }

  const char *reply = string_member (obj, "reply");
  const char *event = string_member (obj, "event");
  JsonNode *ok = json_object_get_member (obj, "ok");
  if (!!reply == !!event || (reply && (!ok || json_node_get_value_type (ok) != G_TYPE_BOOLEAN)))
    {
      shutdown_client (self, "invalid-response");
      return;
    }
  if (!self->ready)
    {
      if (g_strcmp0 (reply, "1") != 0 || !json_node_get_boolean (ok) ||
          (self->desktop && !supports_feature (obj, "desktop")) ||
          (self->receiver && !supports_feature (obj, "receiver")))
        {
          shutdown_client (self, "hello-rejected");
          return;
        }
      remove_source (&self->deadline);
      self->ready = TRUE;
      g_signal_emit (self, signals[READY], 0);
      return;
    }
  if (g_strcmp0 (event, "progress") == 0)
    {
      gint64 now = g_get_monotonic_time ();
      if (now < self->next_progress)
        return;
      self->next_progress = now + G_USEC_PER_SEC / 4;
    }
  g_signal_emit (self, signals[MESSAGE], 0, self->line->str);
}

static void
read_done (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(NdGoClient) self = data;
  GInputStream *stream = G_INPUT_STREAM (object);
  g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish (stream, result, NULL);

  if (self->closed)
    return;
  gboolean output = stream == g_subprocess_get_stdout_pipe (self->child);
  if (!bytes || !g_bytes_get_size (bytes))
    {
      if (output)
        shutdown_client (self, self->line->len ? "truncated-frame" : "eof");
      return;
    }
  /* Drain stderr without logging untrusted paths, credentials or PINs. */
  if (output && !self->reason)
    {
      gsize len;
      const char *buf = g_bytes_get_data (bytes, &len);
      while (len && !self->reason && !self->closed)
        {
          const char *end = memchr (buf, '\n', len);
          gsize count = end ? (gsize) (end - buf) : len;
          if (count > MAX_LINE - self->line->len)
            {
              shutdown_client (self, "line-too-long");
              break;
            }
          g_string_append_len (self->line, buf, count);
          if (!end)
            break;
          handle_frame (self);
          g_string_truncate (self->line, 0);
          buf += count + 1;
          len -= count + 1;
        }
    }
  if (!self->closed)
    read_pipe (self, stream);
}

static void
read_pipe (NdGoClient *self, GInputStream *stream)
{
  g_input_stream_read_bytes_async (stream, 8192, G_PRIORITY_DEFAULT, self->io,
                                   read_done, g_object_ref (self));
}

static void
write_done (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(NdGoClient) self = data;
  gboolean ok = g_output_stream_write_all_finish (G_OUTPUT_STREAM (object), result, NULL, NULL);
  g_free (g_queue_pop_head (&self->queue));
  self->writing = FALSE;
  if (self->closed)
    return;
  if (self->reason)
    g_output_stream_close_async (G_OUTPUT_STREAM (object), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
  else if (!ok)
    shutdown_client (self, "write-failed");
  else
    write_next (self);
}

static void
write_next (NdGoClient *self)
{
  const char *frame = g_queue_peek_head (&self->queue);
  if (!frame || self->writing)
    return;
  self->writing = TRUE;
  g_output_stream_write_all_async (g_subprocess_get_stdin_pipe (self->child),
                                   frame, strlen (frame), G_PRIORITY_DEFAULT, self->writes,
                                   write_done, g_object_ref (self));
}

gboolean
nd_go_client_send (NdGoClient *self, const char *json, GError **error)
{
  if (!self->ready || self->reason || self->closed)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_CLOSED, "Helper not ready");
      return FALSE;
    }
  if (self->queue.length >= MAX_QUEUE)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK, "Helper queue full");
      return FALSE;
    }
  g_autoptr(JsonParser) parser = json_parser_new ();
  JsonObject *obj = json ? parse_frame (parser, json, strlen (json)) : NULL;
  if (!obj || !string_member (obj, "id") || !string_member (obj, "op"))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid helper request");
      return FALSE;
    }
  g_queue_push_tail (&self->queue, g_strconcat (json, "\n", NULL));
  write_next (self);
  return TRUE;
}

void
nd_go_client_stop (NdGoClient *self)
{
  shutdown_client (self, "");
}

void
nd_go_client_start (NdGoClient *self, GCancellable *cancellable)
{
  if (self->started || self->closed)
    return;
  self->started = TRUE;
  if (g_cancellable_is_cancelled (cancellable))
    {
      nd_go_client_stop (self);
      return;
    }
  if (self->path && g_path_is_absolute (self->path) &&
      (!self->desktop || self->desktop_fd >= 0))
    {
      g_autoptr (GSubprocessLauncher) launcher =
        g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                   G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                   G_SUBPROCESS_FLAGS_STDERR_PIPE);
      if (self->desktop)
        {
          g_subprocess_launcher_take_fd (launcher, self->desktop_fd, 3);
          self->desktop_fd = -1;
        }
      const char *mode = "--ipc";
      if (self->desktop)
        mode = "--ipc-desktop";
      else if (self->receiver)
        mode = "--ipc-receiver";
      self->child = g_subprocess_launcher_spawn (launcher, NULL, self->path,
                                                 mode, NULL);
    }
  if (!self->child)
    {
      finish (self, "helper-unavailable");
      return;
    }
  /* wait_async owns a reference until finish removes the remaining sources. */
  g_subprocess_wait_async (self->child, NULL, child_exited, g_object_ref (self));
  if (cancellable)
    {
      g_autoptr(GSource) source = g_cancellable_source_new (cancellable);
      g_source_set_callback (source, G_SOURCE_FUNC (cancelled), self, NULL);
      self->cancellation = g_source_attach (source, NULL);
    }
  self->deadline = g_timeout_add (3000, hello_timeout, self);
  read_pipe (self, g_subprocess_get_stdout_pipe (self->child));
  read_pipe (self, g_subprocess_get_stderr_pipe (self->child));
  g_queue_push_tail (&self->queue, g_strdup (HELLO "\n"));
  write_next (self);
}

static void
nd_go_client_finalize (GObject *object)
{
  NdGoClient *self = ND_GO_CLIENT (object);
  g_queue_clear_full (&self->queue, g_free);
  g_string_free (self->line, TRUE);
  g_object_unref (self->io);
  g_object_unref (self->writes);
  if (self->desktop_fd >= 0)
    close (self->desktop_fd);
  g_free (self->path);
  G_OBJECT_CLASS (nd_go_client_parent_class)->finalize (object);
}

static void
nd_go_client_class_init (NdGoClientClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_go_client_finalize;
  signals[READY] = g_signal_new ("ready", ND_TYPE_GO_CLIENT, G_SIGNAL_RUN_LAST,
                                 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[MESSAGE] = g_signal_new ("message", ND_TYPE_GO_CLIENT, G_SIGNAL_RUN_LAST,
                                   0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
  signals[CLOSED] = g_signal_new ("closed", ND_TYPE_GO_CLIENT, G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
nd_go_client_init (NdGoClient *self)
{
  self->desktop_fd = -1;
  self->line = g_string_new (NULL);
  self->io = g_cancellable_new ();
  self->writes = g_cancellable_new ();
}

NdGoClient *
nd_go_client_new (const char *path)
{
  NdGoClient *self = g_object_new (ND_TYPE_GO_CLIENT, NULL);
  self->path = g_strdup (path ? path : ND_GO_HELPER_PATH);
  return self;
}

NdGoClient *
nd_go_client_new_desktop (const char *path, int fd)
{
  NdGoClient *self = nd_go_client_new (path);
  self->desktop = TRUE;
  self->desktop_fd = fd;
  return self;
}

NdGoClient *
nd_go_client_new_receiver (const char *path)
{
  NdGoClient *self = nd_go_client_new (path);
  self->receiver = TRUE;
  return self;
}
