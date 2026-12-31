/* cc-comm.c
 *
 * Copyright 2022 Anupam Kumar <kyteinsky@gmail.com>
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

#include "cc-comm.h"
#include "cc-network.h"

/* function decl */
static void cc_comm_close_connection (CcComm *comm,
                                      GError *error);

static void
cc_comm_parse_received_data (CcComm *comm, GByteArray *arr)
{
  Cast__Channel__CastMessage *message;

  message = cast__channel__cast_message__unpack (NULL, arr->len, arr->data);
  if (message == NULL)
    {
      g_warning ("CcComm: Failed to unpack received data");
      return;
    }

  comm->closure->message_received_cb (comm->closure->userdata, message);

  cast__channel__cast_message__free_unpacked (message, NULL);
}

static gboolean
cc_comm_accept_certificate (GTlsClientConnection *conn,
                            GTlsCertificate      *cert,
                            GTlsCertificateFlags  errors,
                            gpointer              user_data)
{
  /* chromecast uses a self-signed certificate */
  if (errors & G_TLS_CERTIFICATE_UNKNOWN_CA || errors & G_TLS_CERTIFICATE_BAD_IDENTITY)
    return TRUE;

  g_print ("Certificate would have been rejected ( ");
  if (errors & G_TLS_CERTIFICATE_UNKNOWN_CA)
    g_print ("unknown-ca ");
  if (errors & G_TLS_CERTIFICATE_BAD_IDENTITY)
    g_print ("bad-identity ");
  if (errors & G_TLS_CERTIFICATE_NOT_ACTIVATED)
    g_print ("not-activated ");
  if (errors & G_TLS_CERTIFICATE_EXPIRED)
    g_print ("expired ");
  if (errors & G_TLS_CERTIFICATE_REVOKED)
    g_print ("revoked ");
  if (errors & G_TLS_CERTIFICATE_INSECURE)
    g_print ("insecure ");
  g_print (") but accepting anyway.\n");

  return TRUE;
}

static gboolean
on_read_bytes (GPollableInputStream *istream, CcComm *comm)
{
  guint8 buffer[4096];
  g_autoptr (GError) err = NULL;
  guint needed = (comm->expected ? comm->expected : 4) - comm->incoming->len;
  gssize n = g_pollable_input_stream_read_nonblocking (istream, buffer, MIN (needed, sizeof buffer),
                                                       comm->cancellable, &err);
  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK))
    return G_SOURCE_CONTINUE;
  if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return G_SOURCE_REMOVE;
  if (n <= 0)
    goto failed;
  g_byte_array_append (comm->incoming, buffer, n);
  if (n < needed)
    return G_SOURCE_CONTINUE;
  if (!comm->expected)
    {
      guint32 size;
      memcpy (&size, comm->incoming->data, sizeof size);
      comm->expected = GUINT32_FROM_BE (size);
      if (!comm->expected || comm->expected > 1024 * 1024)
        goto failed;
      g_byte_array_set_size (comm->incoming, 0);
    }
  else
    {
      g_autoptr (GByteArray) frame = comm->incoming;
      comm->incoming = g_byte_array_new ();
      comm->expected = 0;
      cc_comm_parse_received_data (comm, frame);
    }
  return G_SOURCE_CONTINUE;

failed:
  cc_comm_close_connection (comm, g_error_new_literal (CC_ERROR, CC_ERROR_TLS_READ_FAILED,
                                                       "Could not read Cast frame"));
  return G_SOURCE_REMOVE;
}

static void
tls_handshake_cb (GObject      *source_object,
                  GAsyncResult *res,
                  gpointer      user_data)
{
  g_autoptr(GError) error = NULL;
  GInputStream *istream;
  gboolean success;
  CcComm *comm;

  GTlsConnection *tls_conn = G_TLS_CONNECTION (source_object);

  success = g_tls_connection_handshake_finish (tls_conn, res, &error);

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  /* finish() detaches the non-owning pointer even when completion is queued. */
  comm = g_object_get_data (source_object, "nd-comm");
  if (!comm)
    return;

  if (!success)
    {
      GError *error_ = g_error_new (CC_ERROR,
                                    CC_ERROR_HANDSHAKE_FAILED,
                                    "Failed to perform TLS handshake");
      g_warning ("CcComm: %s", error_->message);
      cc_comm_close_connection (comm, error_);
      return;
    }

  istream = g_io_stream_get_input_stream (comm->con);
  comm->input_source = g_pollable_input_stream_create_source (G_POLLABLE_INPUT_STREAM (istream),
                                                              comm->cancellable);
  g_source_set_callback (comm->input_source, (GSourceFunc) on_read_bytes, comm, NULL);
  g_source_attach (comm->input_source, NULL);

  comm->closure->handshake_completed (comm->closure->userdata);
}

gboolean
cc_comm_make_connection (CcComm *comm, gchar *remote_address, GError **error)
{
  g_autoptr (GInetAddress) peer = cc_network_parse (remote_address);
  g_autoptr (GSocketAddress) target = NULL;
  g_autoptr (GSocketAddress) local = NULL;
  g_autoptr (GSocketAddress) actual = NULL;
  g_autoptr (GSocketAddress) bind_address = NULL;
  g_autoptr (GSocket) route = NULL;
  g_autoptr (GSocket) socket = NULL;
  g_autoptr (GSocketConnection) transport = NULL;
  g_autofree gchar *source = NULL;

  g_return_val_if_fail (comm->con == NULL, FALSE);
  if (!peer || !comm->interface_index)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Cast route");
      return FALSE;
    }

  /* Query routing without sending a datagram, before opening any TCP connection. */
  target = g_inet_socket_address_new (peer, 8009);
  route = g_socket_new (G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, G_SOCKET_PROTOCOL_UDP, error);
  if (!route || !g_socket_connect (route, target, comm->cancellable, error))
    return FALSE;
  local = g_socket_get_local_address (route, error);
  if (!local)
    return FALSE;
  GInetAddress *ip = g_inet_socket_address_get_address (G_INET_SOCKET_ADDRESS (local));
  source = g_inet_address_to_string (ip);
  if (!cc_network_validate (source, remote_address, comm->interface_index, error))
    return FALSE;

  socket = g_socket_new (G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, error);
  if (!socket)
    return FALSE;
  g_socket_set_timeout (socket, 5);
  bind_address = g_inet_socket_address_new (ip, 0);
  if (!g_socket_bind (socket, bind_address, FALSE, error) ||
      !g_socket_connect (socket, target, comm->cancellable, error))
    return FALSE;
  actual = g_socket_get_remote_address (socket, error);
  if (!actual)
    return FALSE;
  if (!cc_network_matches (g_inet_socket_address_get_address (G_INET_SOCKET_ADDRESS (actual)), remote_address) ||
      g_inet_socket_address_get_port (G_INET_SOCKET_ADDRESS (actual)) != 8009)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "Unexpected Cast peer");
      return FALSE;
    }

  transport = g_socket_connection_factory_create_connection (socket);
  comm->con = g_tls_client_connection_new (G_IO_STREAM (transport), G_SOCKET_CONNECTABLE (target), error);
  if (!comm->con)
    return FALSE;
  comm->local_address = g_steal_pointer (&source);
  comm->incoming = g_byte_array_new ();
  comm->expected = 0;
  g_signal_connect (comm->con, "accept-certificate", G_CALLBACK (cc_comm_accept_certificate), NULL);
  g_object_set_data (G_OBJECT (comm->con), "nd-comm", comm);
  g_tls_connection_handshake_async (G_TLS_CONNECTION (comm->con), G_PRIORITY_DEFAULT,
                                    comm->cancellable, tls_handshake_cb, NULL);

  /* generate a unique sender id */
  comm->sender_id = g_strdup_printf ("%s%d", CC_DEFAULT_SENDER_ID, g_random_int_range (100, 1000));

  return TRUE;
}

static gboolean
cc_comm_tls_send (CcComm  * comm,
                  uint8_t * message,
                  gssize    size)
{
  GOutputStream *ostream;

  g_autoptr(GError) err = NULL;

  if (g_cancellable_is_cancelled (comm->cancellable))
    return FALSE;

  if (!G_IS_TLS_CONNECTION (comm->con))
    {
      GError *error_ = g_error_new (CC_ERROR,
                                    CC_ERROR_NO_TLS_CONN,
                                    "TLS connection not found");
      g_warning ("CcComm: %s", error_->message);
      cc_comm_close_connection (comm, error_);
      return FALSE;
    }

  ostream = g_io_stream_get_output_stream (comm->con);
  return g_output_stream_write_all (ostream, message, size, NULL, comm->cancellable, &err);
}

static void
cc_comm_build_message (Cast__Channel__CastMessage             *message,
                       gchar                                  *sender_id,
                       gchar                                  *destination_id,
                       CcMessageType                           message_type,
                       Cast__Channel__CastMessage__PayloadType payload_type,
                       ProtobufCBinaryData                    *binary_payload,
                       gchar                                  *utf8_payload)
{
  cast__channel__cast_message__init (message);

  message->protocol_version = CAST__CHANNEL__CAST_MESSAGE__PROTOCOL_VERSION__CASTV2_1_0;
  message->source_id = sender_id;
  message->destination_id = destination_id;

  switch (message_type)
    {
    case CC_MESSAGE_TYPE_AUTH:
      message->namespace_ = CC_NAMESPACE_AUTH;
      break;

    case CC_MESSAGE_TYPE_CONNECT:
    case CC_MESSAGE_TYPE_DISCONNECT:
      message->namespace_ = CC_NAMESPACE_CONNECTION;
      break;

    case CC_MESSAGE_TYPE_PING:
    case CC_MESSAGE_TYPE_PONG:
      message->namespace_ = CC_NAMESPACE_HEARTBEAT;
      break;

    case CC_MESSAGE_TYPE_RECEIVER:
      message->namespace_ = CC_NAMESPACE_RECEIVER;
      break;

    case CC_MESSAGE_TYPE_MEDIA:
      message->namespace_ = CC_NAMESPACE_MEDIA;
      break;

    default:
      g_assert_not_reached ();
    }

  message->payload_type = payload_type;
  switch (payload_type)
    {
    case CAST__CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__BINARY:
      message->payload_binary = *binary_payload;
      message->has_payload_binary = 1;
      break;

    case CAST__CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__STRING:
      message->payload_utf8 = utf8_payload;
      message->has_payload_binary = 0;
      break;

    default:
      g_assert_not_reached ();
    }
}

gboolean
cc_comm_send_request (CcComm       *comm,
                      gchar        *destination_id,
                      CcMessageType message_type,
                      gchar        *utf8_payload)
{
  Cast__Channel__CastMessage message;
  guint32 packed_size = 0;
  guint32 packed_size_be;
  g_autofree uint8_t *sock_buffer = NULL;

  switch (message_type)
    {
    /* CAST__CHANNEL__CAST_MESSAGE__PROTOCOL_VERSION__CASTV2_1_3 allows for binary payloads over utf8 */
    case CC_MESSAGE_TYPE_AUTH:
      {
        ProtobufCBinaryData binary_payload;
        binary_payload.data = NULL;
        binary_payload.len = 0;

        cc_comm_build_message (&message,
                               comm->sender_id,
                               destination_id,
                               message_type,
                               CAST__CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__BINARY,
                               &binary_payload,
                               NULL);
        break;
      }

    default:
      cc_comm_build_message (&message,
                             comm->sender_id,
                             destination_id,
                             message_type,
                             CAST__CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__STRING,
                             NULL,
                             utf8_payload);
    }

  packed_size = cast__channel__cast_message__get_packed_size (&message);
  sock_buffer = malloc (4 + packed_size);

  packed_size_be = GUINT32_TO_BE (packed_size);

  memcpy (sock_buffer, &packed_size_be, 4);
  cast__channel__cast_message__pack (&message, 4 + sock_buffer);

  return cc_comm_tls_send (comm,
                           sock_buffer,
                           packed_size + 4);
}

static void
cc_comm_close_connection (CcComm *comm, GError *error)
{
  if (comm->closure)
    comm->closure->error_close_connection_cb (comm->closure->userdata, error);
  else
    g_error_free (error);
}

void
cc_comm_finish (CcComm *comm)
{
  g_autoptr(GError) error = NULL;
  g_debug ("CcComm: Finishing");

  g_clear_pointer (&comm->sender_id, g_free);
  g_clear_pointer (&comm->local_address, g_free);
  if (comm->input_source)
    {
      g_source_destroy (comm->input_source);
      g_clear_pointer (&comm->input_source, g_source_unref);
    }
  g_clear_pointer (&comm->incoming, g_byte_array_unref);

  /* close the socket connection */
  if (comm->con != NULL)
    {
      g_object_set_data (G_OBJECT (comm->con), "nd-comm", NULL);
      if (!g_io_stream_close (G_IO_STREAM (comm->con), NULL, &error))
        g_warning ("CcComm: Error closing communication client connection");

      g_clear_object (&comm->con);
    }
}
