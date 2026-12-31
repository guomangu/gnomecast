/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <libportal/portal.h>
#include <stdio.h>
#include <pulse/context.h>
#include <dlfcn.h>
#include <sys/socket.h>
#include <glib-unix.h>
#include <adwaita.h>
static guint attempt;
#include <unistd.h>

/* Reject PulseAudio initialization in the muted native retry scenario.
 * Forward unrelated calls unchanged in the other scenarios. */
pa_context *
pa_context_new_with_proplist (pa_mainloop_api *api, const char *name, const pa_proplist *props)
{
  if (g_getenv ("NATIVE_RETRY") && g_getenv ("MUTE_AUDIO"))
    g_error ("Muted native capture attempted to open PulseAudio");
  pa_context *(*next) (pa_mainloop_api *, const char *, const pa_proplist *) =
    dlsym (RTLD_NEXT, "pa_context_new_with_proplist");
  g_assert_nonnull (next);
  return next (api, name, props);
}

static void
record (const char *event)
{
  FILE *out = fopen ("/tmp/actions", "a");
  g_assert_nonnull (out);
  fprintf (out, "%s\n", event);
  fclose (out);
}

XdpPortal *
xdp_portal_initable_new (GError **error)
{
  return g_object_new (XDP_TYPE_PORTAL, NULL);
}

void
xdp_portal_create_screencast_session (XdpPortal *portal, XdpOutputType outputs,
                                      XdpScreencastFlags flags, XdpCursorMode cursor,
                                      XdpPersistMode persist, const char *token,
                                      GCancellable *cancel, GAsyncReadyCallback cb, gpointer data)
{
  g_assert_cmpint (outputs, ==, XDP_OUTPUT_MONITOR | XDP_OUTPUT_WINDOW | XDP_OUTPUT_VIRTUAL);
  g_assert_cmpint (flags, ==, XDP_SCREENCAST_FLAG_NONE);
  g_assert_cmpint (persist, ==, XDP_PERSIST_MODE_NONE);
  g_assert_null (token);
  attempt++;
  record ("create");
  g_autoptr (GTask) task = g_task_new (portal, cancel, cb, data);
  if (g_getenv ("NATIVE_RETRY") && attempt == 5)
    {
      record ("unavailable");
      g_task_return_new_error (task, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN, "No portal");
      return;
    }
  /* Uninitialized libportal internals cannot run real finalizers. */
  XdpSession *session = g_object_new (XDP_TYPE_SESSION, NULL);
  g_task_return_pointer (task, g_object_ref (session), g_object_unref);
}

XdpSession *
xdp_portal_create_screencast_session_finish (XdpPortal *portal, GAsyncResult *result, GError **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

void
xdp_session_start (XdpSession *session, XdpParent *parent, GCancellable *cancel,
                   GAsyncReadyCallback cb, gpointer data)
{
  g_assert_nonnull (parent);
  g_autoptr (GTask) task = g_task_new (session, cancel, cb, data);
  gboolean denied = g_getenv ("DENY") || (g_getenv ("NATIVE_RETRY") && attempt == 1);
  record (denied ? "deny" : "accept");
  if (denied)
    g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Test refusal");
  else
    g_task_return_boolean (task, TRUE);
}

gboolean
xdp_session_start_finish (XdpSession *session, GAsyncResult *result, GError **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

GVariant *
xdp_session_get_streams (XdpSession *session)
{
  GVariant *v = g_variant_ref_sink (g_variant_parse (G_VARIANT_TYPE ("a(ua{sv})"),
                                                   g_getenv ("VIRTUAL") ? "[(73, {'source_type': <uint32 4>})]" :
                                                   g_getenv ("WINDOW_MODE") ? "[(42, {'source_type': <uint32 2>})]" :
                                                   g_getenv ("NATIVE_RETRY") && attempt == 2 ?
                                                   "[(42, {}), (43, {})]" : "[(42, {})]", NULL, NULL, NULL));
  g_object_set_data_full (G_OBJECT (session), "streams", v, (GDestroyNotify) g_variant_unref);
  return v;
}

static gboolean
close_session (gpointer data)
{
  if (!g_file_test ("/tmp/playing", G_FILE_TEST_EXISTS))
    return G_SOURCE_CONTINUE;
  record ("portal-closed");
  g_signal_emit_by_name (data, "closed");
  return G_SOURCE_REMOVE;
}

static gboolean
verify_hangup (gint fd, GIOCondition condition, gpointer unused)
{
  char byte;
  g_assert_cmpint (read (fd, &byte, 1), ==, 0);
  close (fd);
  record ("fd-closed");
  return G_SOURCE_REMOVE;
}

int
xdp_session_open_pipewire_remote (XdpSession *session)
{
  if (g_getenv ("NATIVE_RETRY") && attempt == 3)
    {
      record ("invalid-fd");
      return -1;
    }
  int fds[2];
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
  if (g_getenv ("NATIVE_RETRY"))
    {
      g_unix_fd_add (fds[1], G_IO_HUP, verify_hangup, NULL);
      record ("revoked");
      g_signal_emit_by_name (session, "closed");
      return fds[0];
    }
  g_assert_cmpint (write (fds[1], "test", 4), ==, 4);
  close (fds[1]);
  record ("open");
  g_timeout_add_full (G_PRIORITY_DEFAULT, 200, close_session, g_object_ref (session), g_object_unref);
  return fds[0];
}

void
xdp_session_close (XdpSession *session)
{
}

#include <gtk/gtk.h>

/* Locate the mapped row so xdotool can click it regardless of font metrics. */
static gboolean
locate_row (GtkWidget *widget, GtkWidget *window)
{
  if (GTK_IS_LIST_BOX_ROW (widget) && gtk_widget_get_mapped (widget) &&
      (g_getenv ("NATIVE_RETRY") ?
       (ADW_IS_PREFERENCES_ROW (widget) &&
        g_strcmp0 (adw_preferences_row_get_title (ADW_PREFERENCES_ROW (widget)), "Dummy WFD Sink") == 0) :
       g_object_get_data (G_OBJECT (widget), "go-route") != NULL))
    {
      graphene_rect_t rect;
      if (!gtk_widget_compute_bounds (widget, window, &rect) || rect.size.height < 10)
        return FALSE;
      g_autofree char *xy = g_strdup_printf ("%d %d\n", (int) (rect.origin.x + rect.size.width / 2),
                                            (int) (rect.origin.y + rect.size.height / 2));
      g_file_set_contents ("/tmp/coords", xy, -1, NULL);
      return TRUE;
    }
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (locate_row (child, window))
      return TRUE;
  return FALSE;
}

static void
inspect_diagnostics (GtkWidget *widget)
{
  static const char *steps[] = { "listening", "playing", "requested", "sending" };
  static const char *phases[] = { "Listening for the receiver", "Listening for the receiver",
                                  "Stream requested", "Sending media" };
  static guint step;
  static int first_time = -1;

  if (GTK_IS_LABEL (widget))
    {
      const char *id = gtk_buildable_get_buildable_id (GTK_BUILDABLE (widget));
      const char *text = gtk_label_get_text (GTK_LABEL (widget));
      if (g_strcmp0 (id, "connect_diagnostics") == 0 ||
          g_strcmp0 (id, "stream_diagnostics") == 0)
        {
          g_assert_null (strstr (text, "://"));
          g_assert_null (strstr (text, "test-secret"));
          if (!g_file_test ("/tmp/sending-issued", G_FILE_TEST_EXISTS))
            g_assert_null (strstr (text, "Sending media"));
          if (step >= G_N_ELEMENTS (steps) || !gtk_widget_get_mapped (widget) ||
              g_strcmp0 (id, step ? "stream_diagnostics" : "connect_diagnostics") != 0 ||
              !strstr (text, phases[step]))
            return;
          g_assert_nonnull (strstr (text, "Go2TV"));
          const char *protocol = g_getenv ("PROTOCOL");
          g_assert_nonnull (strstr (text, g_strcmp0 (protocol, "cast") == 0 ? "Google Cast" :
                                   g_strcmp0 (protocol, "dlna") == 0 ? "DLNA" : "AirPlay"));
          g_assert_nonnull (strstr (text, "test0"));
          g_assert_nonnull (strstr (text, "Local port 45678"));
          g_assert_cmpint (strstr (text, "Playback confirmed") != NULL, ==, step > 0);
          if (step == 3)
            {
              const char *encoder = g_getenv ("TEST_ENCODER");
              g_assert_nonnull (encoder);
              g_autofree char *expected = g_strconcat ("Encoder · ", encoder, NULL);
              g_assert_nonnull (strstr (text, expected));
            }
          else
            g_assert_null (strstr (text, "Encoder · "));
          int minutes, seconds;
          const char *clock = strchr (text, '\n');
          g_assert_nonnull (clock);
          g_assert_cmpint (sscanf (clock, "%d:%d", &minutes, &seconds), ==, 2);
          int elapsed = minutes * 60 + seconds;
          if (!step)
            first_time = elapsed;
          if (step == 3 && elapsed <= first_time)
            return;
          g_autofree char *ack = g_strconcat ("/tmp/seen-", steps[step], NULL);
          g_print ("GTK %s: %s\n", id, text);
          step++;
          g_assert_true (g_file_set_contents (ack, "", 0, NULL));
        }
    }
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    inspect_diagnostics (child);
}

static gboolean
press_button (GtkWidget *widget, const gchar *label)
{
  if (GTK_IS_BUTTON (widget) && gtk_widget_get_mapped (widget) &&
      g_strcmp0 (gtk_button_get_label (GTK_BUTTON (widget)), label) == 0)
    return gtk_widget_activate (widget);
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (press_button (child, label))
      return TRUE;
  return FALSE;
}

static gboolean
configure_toggle (GtkWidget *widget, const char *id, gboolean initial, const char *toggle)
{
  if (GTK_IS_CHECK_BUTTON (widget) && gtk_widget_get_mapped (widget) &&
      g_strcmp0 (gtk_buildable_get_buildable_id (GTK_BUILDABLE (widget)), id) == 0)
    {
      GtkCheckButton *button = GTK_CHECK_BUTTON (widget);
      g_assert_cmpint (gtk_check_button_get_active (button), ==, initial);
      if (g_getenv (toggle))
        {
          g_assert_true (gtk_widget_activate (widget));
          g_assert_cmpint (gtk_check_button_get_active (button), ==, !initial);
        }
      return TRUE;
    }
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (configure_toggle (child, id, initial, toggle))
      return TRUE;
  return FALSE;
}

static gboolean
locate (gpointer data)
{
  if (!gtk_is_initialized ())
    return G_SOURCE_CONTINUE;
  g_autoptr (GList) windows = gtk_window_list_toplevels ();
  for (GList *w = windows; w; w = w->next)
    {
      if (g_getenv ("NATIVE_RETRY") && ADW_IS_APPLICATION_WINDOW (w->data))
        {
          AdwDialog *dialog = adw_application_window_get_visible_dialog (w->data);
          if (ADW_IS_ALERT_DIALOG (dialog) && !g_object_get_data (G_OBJECT (dialog), "seen"))
            {
              g_object_set_data (G_OBJECT (dialog), "seen", GINT_TO_POINTER (1));
              g_assert_nonnull (adw_alert_dialog_get_body (ADW_ALERT_DIALOG (dialog)));
              record ("alert");
            }
        }
      const char *mode = g_getenv ("WINDOW_MODE");
      static gboolean selected;
      if (mode && !selected && ADW_IS_APPLICATION_WINDOW (w->data))
        {
          AdwDialog *dialog = adw_application_window_get_visible_dialog (w->data);
          if (ADW_IS_ALERT_DIALOG (dialog))
            {
              AdwAlertDialog *framing = ADW_ALERT_DIALOG (dialog);
              g_assert_cmpstr (adw_alert_dialog_get_default_response (framing), ==, "fill");
              g_assert_cmpstr (adw_alert_dialog_get_close_response (framing), ==, "cancel");
              g_assert_nonnull (strstr (adw_alert_dialog_get_body (framing), "16:9"));
              g_assert_nonnull (strstr (adw_alert_dialog_get_body (framing), "Alt+Space"));
              selected = press_button (GTK_WIDGET (dialog), adw_alert_dialog_get_response_label (framing, mode));
              if (selected)
                record (mode);
            }
        }
      inspect_diagnostics (w->data);
      static gboolean audio_ready, economy_ready, software_ready;
      if (!audio_ready)
        audio_ready = configure_toggle (w->data, "system_audio", TRUE, "MUTE_AUDIO");
      if (!economy_ready)
        economy_ready = configure_toggle (w->data, "economy", FALSE, "TEST_ECONOMY");
      if (!software_ready)
        software_ready = configure_toggle (w->data, "software", FALSE, "TEST_SOFTWARE");
      if (audio_ready && economy_ready && software_ready)
        locate_row (w->data, w->data);
    }
  return G_SOURCE_CONTINUE;
}

__attribute__((constructor)) static void
start_locator (void)
{
  g_timeout_add (100, locate, NULL);
}
