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
                       g_str_equal (mode, "supplicant-timeout") ? "NetworkManager reported a Wi-Fi Direct supplicant timeout." :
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
}

static gboolean
exercise (gpointer unused)
{
  static enum { START, CONNECT, RESULT, REPORT, RETRY } step;
  static char *saved;
  static gint64 retry_at, started;
  const char *mode = g_getenv ("GND_TEST_P2P");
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

      if (step == CONNECT || step == RETRY)
        {
          if (!gtk_widget_get_mapped (cancel))
            break;
          g_assert_false (gtk_widget_get_visible (report));
          g_assert_cmpstr (gtk_label_get_text (GTK_LABEL (report)), ==, "");
          if (step == RETRY)
            {
              g_print ("PASS %s: report persisted and cleared on retry\n", mode);
              g_free (saved);
              exit (EXIT_SUCCESS);
            }
          step = RESULT;
          if (g_str_equal (mode, "cancel"))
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
      if (step != START)
        {
          if (!gtk_widget_get_mapped (report))
            break;
          check_report (GTK_LABEL (report), mode);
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
