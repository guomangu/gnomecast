/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <adwaita.h>
#include <stdlib.h>
#include <string.h>

static GtkWidget *
find_widget (GtkWidget *widget, const char *id)
{
  if (g_strcmp0 (gtk_buildable_get_buildable_id (GTK_BUILDABLE (widget)), id) == 0)
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *match = find_widget (child, id);
      if (match)
        return match;
    }
  return NULL;
}

#define GROUP_PATTERN "\nnftables pattern · p2p-wlan0-*"
#define UNKNOWN_GROUP "Wi-Fi Direct group · Unknown or ambiguous" GROUP_PATTERN
#define KNOWN_GROUP "Wi-Fi Direct group · p2p-wlan0-0" GROUP_PATTERN

static void
check_group (GtkWidget *label, const char *expected)
{
  g_assert_true (gtk_widget_get_mapped (label));
  g_assert_true (gtk_label_get_selectable (GTK_LABEL (label)));
  g_assert_true (g_str_equal (gtk_label_get_text (GTK_LABEL (label)), expected));
}

static void
check_report (GtkLabel *label, const char *mode)
{
  const char *text = gtk_label_get_text (label);
  const char *phase = g_str_equal (mode, "ip") ? "Waiting for an IP address…" :
                      g_str_equal (mode, "rtsp") ? "Waiting for the RTSP connection…" :
                      "Pairing via Wi-Fi Direct…";
  const char *reason = g_str_equal (mode, "timeout") ? "Wi-Fi Direct connection timed out. Local pairing deadline reached." :
                       g_str_equal (mode, "ip") ? "Local IP configuration deadline reached." :
                       g_str_equal (mode, "rtsp") ? "Local RTSP deadline reached." :
                       g_str_equal (mode, "supplicant-timeout") ? "Wi-Fi Direct pairing timed out before an IP address was assigned." :
                       g_str_equal (mode, "disconnect") ? "Miracast disconnected before playback started." :
                       g_str_equal (mode, "error") ? "Wi-Fi Direct setup stopped before IP configuration." :
                       "Connection cancelled.";
  g_assert_true (gtk_label_get_selectable (label));
  g_autofree char *pattern = g_strdup_printf ("^Miracast · [0-9]{2}:[0-9]{2} · %s\n", phase);
  g_assert_true (g_regex_match_simple (pattern, text, 0, 0));
  if (g_str_equal (mode, "timeout"))
    g_assert_false (g_str_has_prefix (text, "Miracast · 00:00"));
  g_assert_true (g_str_has_prefix (strchr (text, '\n') + 1, reason));
  g_assert_false (g_regex_match_simple ("Dummy|token|password|secret|([0-9a-f]{2}:){5}[0-9a-f]{2}|([0-9]{1,3}\\.){3}[0-9]{1,3}", text, G_REGEX_CASELESS, 0));
  g_assert_null (strstr (text, "://"));
  g_assert_true (g_str_has_suffix (text, g_str_equal (mode, "group") ? KNOWN_GROUP : UNKNOWN_GROUP));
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

#define TEST_CIDR "192.168.49.1/24"

static gboolean
exercise (gpointer unused)
{
  static enum { START, ADDRESS, CONNECT, WAIT_GROUP, STREAM, STOPPED, RESULT, REPORT, RETRY } step;
  static GObject *dummy;
  static char *saved;
  static gint64 retry_at, started;
  const char *mode = g_getenv ("GND_TEST_P2P");
  gboolean advanced = g_str_has_prefix (mode, "ipv4");
  gboolean manual = g_str_equal (mode, "ipv4");
  if (!gtk_is_initialized ())
    return G_SOURCE_CONTINUE;
  g_autoptr(GList) windows = gtk_window_list_toplevels ();
  for (GList *w = windows; w; w = w->next)
    {
      GtkWidget *window = w->data;
      if (!ADW_IS_APPLICATION_WINDOW (window) || !gtk_widget_get_mapped (window))
        continue;
      GtkWidget *list = find_widget (window, "find_sink_list");
      GtkWidget *report = find_widget (window, "p2p_report");
      GtkWidget *cancel = find_widget (window, "connect_cancel");
      g_assert_true (GTK_IS_LIST_BOX (list));
      g_assert_true (GTK_IS_LABEL (report));
      g_assert_true (GTK_IS_BUTTON (cancel));

      GtkWidget *toggle = find_widget (window, "ipv4_advanced");
      if (step == ADDRESS)
        {
          AdwDialog *dialog = adw_application_window_get_visible_dialog (ADW_APPLICATION_WINDOW (window));
          if (!dialog || !gtk_widget_get_mapped (GTK_WIDGET (dialog)))
            break;
          AdwAlertDialog *alert = ADW_ALERT_DIALOG (dialog);
          g_assert_cmpstr (adw_alert_dialog_get_heading (alert), ==, "Wi-Fi Direct IPv4");
          g_assert_cmpstr (adw_alert_dialog_get_default_response (alert), ==, "auto");
          g_assert_cmpstr (adw_alert_dialog_get_close_response (alert), ==, "cancel");
          GtkEditable *entry = GTK_EDITABLE (g_object_get_data (G_OBJECT (dialog), "address-entry"));
          g_assert_true (GTK_IS_ENTRY (entry));
          g_assert_cmpstr (gtk_editable_get_text (entry), ==, "");
          g_assert_false (adw_alert_dialog_get_response_enabled (alert, "manual"));
          gtk_editable_set_text (entry, "192.168.49.1/33");
          g_assert_false (adw_alert_dialog_get_response_enabled (alert, "manual"));
          gtk_editable_set_text (entry, TEST_CIDR);
          g_assert_true (adw_alert_dialog_get_response_enabled (alert, "manual"));
          const char *response = manual ? "manual" : "auto";
          g_assert_true (press_button (GTK_WIDGET (dialog), adw_alert_dialog_get_response_label (alert, response)));
          step = CONNECT;
          break;
        }
      GtkWidget *group = find_widget (window, "connect_p2p_group");
      if (step == WAIT_GROUP)
        {
          if (g_str_equal (gtk_label_get_text (GTK_LABEL (group)), UNKNOWN_GROUP))
            break;
          check_group (group, KNOWN_GROUP);
          if (g_str_equal (mode, "group-stream"))
            step = STREAM;
          else
            {
              step = RESULT;
              g_signal_emit_by_name (cancel, "clicked");
            }
          break;
        }
      if (step == STREAM)
        {
          GtkWidget *stop = find_widget (window, "stream_cancel");
          if (!gtk_widget_get_mapped (stop))
            break;
          check_group (find_widget (window, "stream_p2p_group"), KNOWN_GROUP);
          step = STOPPED;
          g_signal_emit_by_name (stop, "clicked");
          break;
        }
      if (step == CONNECT || step == RETRY)
        {
          if (!gtk_widget_get_mapped (cancel))
            break;
          g_assert_false (gtk_widget_get_visible (report));
          g_assert_cmpstr (gtk_label_get_text (GTK_LABEL (report)), ==, "");
          if (advanced)
            {
              g_assert_false (gtk_check_button_get_active (GTK_CHECK_BUTTON (toggle)));
              const char *address = g_object_get_data (dummy, "nd-test-ipv4");
              g_assert_true (g_strcmp0 (address, manual && step == CONNECT ? TEST_CIDR : NULL) == 0);
              GtkWidget *details = find_widget (window, "connect_diagnostics");
              g_assert_null (strstr (gtk_label_get_text (GTK_LABEL (details)), "192.168.49.1"));
            }
          if (g_str_has_prefix (mode, "group"))
            check_group (group, UNKNOWN_GROUP);
          if (step == RETRY)
            {
              g_print ("PASS %s: report persisted and cleared on retry\n", mode);
              g_free (saved);
              exit (EXIT_SUCCESS);
            }
          step = g_str_has_prefix (mode, "group") ? WAIT_GROUP : RESULT;
          if (advanced || g_str_equal (mode, "cancel"))
            g_signal_emit_by_name (cancel, "clicked");
          break;
        }
      if (step == RESULT && (g_str_equal (mode, "error") || g_str_equal (mode, "supplicant-timeout")))
        {
          GtkWidget *diagnostic = find_widget (window, "error_diagnostics");
          GtkWidget *back = find_widget (window, "error_return");
          if (!gtk_widget_get_mapped (diagnostic) || !gtk_widget_get_mapped (back))
            break;
          check_report (GTK_LABEL (diagnostic), mode);
          saved = g_strdup (gtk_label_get_text (GTK_LABEL (diagnostic)));
          step = REPORT;
          g_signal_emit_by_name (back, "clicked");
          break;
        }
      if (!gtk_widget_get_mapped (list))
        break;
      GtkListBoxRow *row = gtk_list_box_get_row_at_index (GTK_LIST_BOX (list), 0);
      if (!row || !gtk_widget_get_mapped (GTK_WIDGET (row)))
        break;
      if (step == STOPPED)
        g_assert_false (gtk_widget_get_visible (report));
      else if (step != START)
        {
          if (!gtk_widget_get_mapped (report))
            break;
          check_report (GTK_LABEL (report), mode);
          if (advanced)
            g_assert_null (g_object_get_data (dummy, "nd-test-ipv4"));
          if (!saved)
            {
              gint64 elapsed = (g_get_monotonic_time () - started) / G_TIME_SPAN_MILLISECOND;
              if (g_str_equal (mode, "ip") || g_str_equal (mode, "rtsp"))
                {
                  gboolean ip = g_str_equal (mode, "ip");
                  g_assert_cmpint (elapsed, >, ip ? 1500 : 2200);
                  g_assert_cmpint (elapsed, <, ip ? 3000 : 3700);
                }
              saved = g_strdup (gtk_label_get_text (GTK_LABEL (report)));
            }
          g_assert_cmpstr (gtk_label_get_text (GTK_LABEL (report)), ==, saved);
          if (!retry_at)
            retry_at = g_get_monotonic_time () + 500 * G_TIME_SPAN_MILLISECOND;
          if (g_get_monotonic_time () < retry_at)
            break;
        }
      started = g_get_monotonic_time ();
      if (step == START && advanced)
        {
          g_assert_true (GTK_IS_CHECK_BUTTON (toggle));
          g_assert_true (gtk_widget_get_mapped (toggle));
          g_assert_false (gtk_check_button_get_active (GTK_CHECK_BUTTON (toggle)));
          gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), TRUE);
          g_object_get (row, "sink", &dummy, NULL);
          if (g_object_class_find_property (G_OBJECT_GET_CLASS (dummy), "sink"))
            {
              g_autoptr(GObject) meta = g_steal_pointer (&dummy);
              g_object_get (meta, "sink", &dummy, NULL);
            }
          g_assert_nonnull (dummy);
          step = ADDRESS;
        }
      else
        step = step == START ? CONNECT : RETRY;
      g_signal_emit_by_name (list, "row-activated", row);
      break;
    }
  return G_SOURCE_CONTINUE;
}

__attribute__((constructor)) static void
start_test (void)
{
  if (g_getenv ("GND_TEST_P2P") && g_getenv ("NETWORK_DISPLAYS_WFD_PATTERN"))
    g_timeout_add (40, exercise, NULL);
}
