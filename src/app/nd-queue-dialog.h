/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gtk/gtk.h>
#include "nd-media-queue.h"

void nd_queue_dialog_show (GtkWindow *parent, NdMediaQueue *queue, gboolean playing);
