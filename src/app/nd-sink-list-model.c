/* nd-sink-list-model.c
 *
 * Copyright 2018 Benjamin Berg <bberg@redhat.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "gnome-network-displays-config.h"
#include "nd-sink-list-model.h"
#include "nd-sink.h"

struct _NdSinkListModel
{
  GObject     parent_instance;

  NdProvider *provider;
  GPtrArray  *list;
};

enum {
  PROP_PROVIDER = 1,
  PROP_LAST,
};

static GParamSpec * props[PROP_LAST] = { NULL, };

static GType
nd_sink_list_model_get_item_type (GListModel *list)
{
  return ND_TYPE_SINK;
}

static guint
nd_sink_list_model_get_n_items (GListModel *list)
{
  NdSinkListModel *self = ND_SINK_LIST_MODEL (list);

  return self->list->len;
}

static gpointer
nd_sink_list_model_get_item (GListModel *list,
                             guint       position)
{
  NdSinkListModel *self = ND_SINK_LIST_MODEL (list);

  if (position >= self->list->len)
    return NULL;
  return g_object_ref (g_ptr_array_index (self->list, position));
}

static void
nd_sink_list_model_model_init (GListModelInterface *iface)
{
  iface->get_item_type = nd_sink_list_model_get_item_type;
  iface->get_n_items = nd_sink_list_model_get_n_items;
  iface->get_item = nd_sink_list_model_get_item;
}

G_DEFINE_TYPE_WITH_CODE (NdSinkListModel, nd_sink_list_model, G_TYPE_OBJECT,
                         G_IMPLEMENT_INTERFACE (G_TYPE_LIST_MODEL, nd_sink_list_model_model_init))

static void
refresh_meta_sinks (NdSinkListModel *self)
{
  /* A NULL notification indicates a change inside a meta sink. */
  if (self->list->len)
    g_list_model_items_changed (G_LIST_MODEL (self), 0, self->list->len, self->list->len);
}

static void
sink_added_cb (NdSinkListModel *self, NdSink *sink, NdProvider *provider)
{
  if (provider != self->provider)
    return;
  if (!sink)
    {
      refresh_meta_sinks (self);
      return;
    }
  if (g_ptr_array_find (self->list, sink, NULL))
    return;
  g_ptr_array_add (self->list, g_object_ref (sink));
  g_list_model_items_changed (G_LIST_MODEL (self), self->list->len - 1, 0, 1);
}

static void
sink_removed_cb (NdSinkListModel *self, NdSink *sink, NdProvider *provider)
{
  guint pos;

  if (provider != self->provider)
    return;
  if (!sink)
    {
      refresh_meta_sinks (self);
      return;
    }
  if (!g_ptr_array_find (self->list, sink, &pos))
    return;
  g_ptr_array_remove_index (self->list, pos);
  g_list_model_items_changed (G_LIST_MODEL (self), pos, 1, 0);
}

static void
nd_sink_list_model_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  NdSinkListModel *sink_list = ND_SINK_LIST_MODEL (object);

  switch (prop_id)
    {
    case PROP_PROVIDER:
      g_value_set_object (value, sink_list->provider);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
nd_sink_list_model_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  NdSinkListModel *sink_list = ND_SINK_LIST_MODEL (object);

  switch (prop_id)
    {
    case PROP_PROVIDER:
      nd_sink_list_model_set_provider (sink_list, g_value_get_object (value));
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
nd_sink_list_model_finalize (GObject *object)
{
  NdSinkListModel *sink_list = ND_SINK_LIST_MODEL (object);

  if (sink_list->provider)
    g_signal_handlers_disconnect_by_data (sink_list->provider, sink_list);
  g_clear_object (&sink_list->provider);
  g_ptr_array_unref (sink_list->list);

  G_OBJECT_CLASS (nd_sink_list_model_parent_class)->finalize (object);
}

static void
nd_sink_list_model_class_init (NdSinkListModelClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = nd_sink_list_model_get_property;
  object_class->set_property = nd_sink_list_model_set_property;
  object_class->finalize = nd_sink_list_model_finalize;

  props[PROP_PROVIDER] =
    g_param_spec_object ("provider", "The sink provider",
                         "The sink provider (usually a MetaProvider) that finds the available sinks.",
                         ND_TYPE_PROVIDER,
                         G_PARAM_EXPLICIT_NOTIFY | G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, PROP_LAST, props);
}

static void
nd_sink_list_model_init (NdSinkListModel *self)
{
  self->list = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * nd_sink_list_model_get_provider
 * @sink_list: a #NdSinkListModel
 *
 * Retrieve the sink provider that is used to populate the sink list.
 *
 * Returns: (transfer none): The sink provider
 */
NdProvider *
nd_sink_list_model_get_provider (NdSinkListModel *sink_list)
{
  return sink_list->provider;
}

/**
 * nd_sink_list_model_set_provider
 * @sink_list: a #NdSinkListModel
 *
 * Set the sink provider that is used to populate the sink list.
 */
void
nd_sink_list_model_set_provider (NdSinkListModel *sink_list,
                                 NdProvider      *provider)
{
  guint old_count = sink_list->list->len;

  if (sink_list->provider == provider)
    return;
  if (sink_list->provider)
    g_signal_handlers_disconnect_by_data (sink_list->provider, sink_list);
  g_set_object (&sink_list->provider, provider);
  g_ptr_array_set_size (sink_list->list, 0);
  if (provider)
    {
      g_autoptr (GList) initial = nd_provider_get_sinks (provider);
      for (GList *item = initial; item; item = item->next)
        if (item->data && !g_ptr_array_find (sink_list->list, item->data, NULL))
          g_ptr_array_add (sink_list->list, g_object_ref (item->data));

      g_signal_connect_object (provider, "sink-added", G_CALLBACK (sink_added_cb),
                               sink_list, G_CONNECT_SWAPPED);
      g_signal_connect_object (provider, "sink-removed", G_CALLBACK (sink_removed_cb),
                               sink_list, G_CONNECT_SWAPPED);
    }

  if (old_count || sink_list->list->len)
    g_list_model_items_changed (G_LIST_MODEL (sink_list), 0, old_count, sink_list->list->len);
  g_object_notify_by_pspec (G_OBJECT (sink_list), props[PROP_PROVIDER]);
}

NdSinkListModel *
nd_sink_list_model_new (NdProvider *provider)
{
  return g_object_new (ND_TYPE_SINK_LIST_MODEL,
                       "provider", provider,
                       NULL);
}
