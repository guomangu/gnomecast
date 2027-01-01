/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-qr-widget.h"
#include <string.h>

/* ISO/IEC 18004 Version 1..10 parameters for Error Correction Level M */
typedef struct
{
  gint version;
  gint total_codewords;
  gint ec_per_block;
  gint g1_blocks;
  gint g1_data;
  gint g2_blocks;
  gint g2_data;
} QrVersionSpec;

static const QrVersionSpec qr_specs_m[] = {
  {  1,  26, 10, 1, 16, 0,  0 },
  {  2,  44, 16, 1, 28, 0,  0 },
  {  3,  70, 26, 1, 44, 0,  0 },
  {  4, 100, 18, 2, 32, 0,  0 },
  {  5, 134, 24, 2, 43, 0,  0 },
  {  6, 172, 16, 4, 27, 0,  0 },
  {  7, 196, 18, 4, 31, 0,  0 },
  {  8, 242, 22, 2, 38, 2, 39 },
  {  9, 292, 22, 3, 36, 2, 37 },
  { 10, 346, 26, 4, 43, 1, 44 },
};

static const gint align_coords[11][3] = {
  { 0,  0,  0 },
  { 0,  0,  0 }, /* V1 */
  { 6, 18,  0 }, /* V2 */
  { 6, 22,  0 }, /* V3 */
  { 6, 26,  0 }, /* V4 */
  { 6, 30,  0 }, /* V5 */
  { 6, 34,  0 }, /* V6 */
  { 6, 22, 38 }, /* V7 */
  { 6, 24, 42 }, /* V8 */
  { 6, 26, 46 }, /* V9 */
  { 6, 28, 50 }, /* V10 */
};

static guint8
gf_mul (guint8 a, guint8 b)
{
  guint8 p = 0;
  for (gint i = 0; i < 8; i++)
    {
      if (b & 1)
        p ^= a;
      gboolean hi = (a & 0x80) != 0;
      a <<= 1;
      if (hi)
        a ^= 0x1D; /* x^8 + x^4 + x^3 + x^2 + 1 */
      b >>= 1;
    }
  return p;
}

static void
rs_compute_ec (const guint8 *data, gint data_len, gint ec_len, guint8 *out_ec)
{
  guint8 gen[32] = { 0 };
  gen[0] = 1;
  guint8 root = 1;
  for (gint i = 0; i < ec_len; i++)
    {
      for (gint j = i + 1; j > 0; j--)
        gen[j] = gen[j - 1] ^ gf_mul (gen[j], root);
      gen[0] = gf_mul (gen[0], root);
      root = gf_mul (root, 2);
    }

  memset (out_ec, 0, ec_len);
  for (gint i = 0; i < data_len; i++)
    {
      guint8 factor = data[i] ^ out_ec[0];
      memmove (out_ec, out_ec + 1, ec_len - 1);
      out_ec[ec_len - 1] = 0;
      for (gint j = 0; j < ec_len; j++)
        out_ec[j] ^= gf_mul (gen[ec_len - 1 - j], factor);
    }
}

static void
set_function_module (guint8 *mat, guint8 *is_func, gint size, gint r, gint c, gboolean dark)
{
  if (r < 0 || r >= size || c < 0 || c >= size)
    return;
  mat[r * size + c] = dark ? 1 : 0;
  is_func[r * size + c] = 1;
}

static void
draw_finder (guint8 *mat, guint8 *is_func, gint size, gint top, gint left)
{
  for (gint dr = -1; dr <= 7; dr++)
    {
      for (gint dc = -1; dc <= 7; dc++)
        {
          gint r = top + dr;
          gint c = left + dc;
          if (r < 0 || r >= size || c < 0 || c >= size)
            continue;
          gboolean dark = (dr >= 0 && dr <= 6 && dc >= 0 && dc <= 6) &&
                          (dr == 0 || dr == 6 || dc == 0 || dc == 6 ||
                           (dr >= 2 && dr <= 4 && dc >= 2 && dc <= 4));
          set_function_module (mat, is_func, size, r, c, dark);
        }
    }
}

static void
draw_alignment (guint8 *mat, guint8 *is_func, gint size, gint cr, gint cc)
{
  for (gint dr = -2; dr <= 2; dr++)
    {
      for (gint dc = -2; dc <= 2; dc++)
        {
          gboolean dark = (ABS (dr) == 2 || ABS (dc) == 2 || (dr == 0 && dc == 0));
          set_function_module (mat, is_func, size, cr + dr, cc + dc, dark);
        }
    }
}

static void
draw_format_bits (guint8 *mat, guint8 *is_func, gint size, gint mask_id)
{
  /* EC Level M = 00 (2 bits), followed by 3-bit mask_id */
  gint data = (0 << 3) | (mask_id & 7);
  gint rem = data;
  for (gint i = 0; i < 10; i++)
    rem = (rem << 1) ^ ((rem >> 9) * 0x537);
  gint bits = ((data << 10) | rem) ^ 0x5412;

  for (gint i = 0; i <= 5; i++)
    set_function_module (mat, is_func, size, 8, i, ((bits >> (14 - i)) & 1) != 0);
  set_function_module (mat, is_func, size, 8, 7, ((bits >> 8) & 1) != 0);
  set_function_module (mat, is_func, size, 8, 8, ((bits >> 7) & 1) != 0);
  set_function_module (mat, is_func, size, 7, 8, ((bits >> 6) & 1) != 0);
  for (gint i = 0; i <= 5; i++)
    set_function_module (mat, is_func, size, 5 - i, 8, ((bits >> (5 - i)) & 1) != 0);

  for (gint i = 0; i < 7; i++)
    set_function_module (mat, is_func, size, size - 1 - i, 8, ((bits >> (14 - i)) & 1) != 0);
  for (gint i = 0; i < 8; i++)
    set_function_module (mat, is_func, size, 8, size - 8 + i, ((bits >> (7 - i)) & 1) != 0);
}

static void
draw_version_bits (guint8 *mat, guint8 *is_func, gint size, gint version)
{
  if (version < 7)
    return;
  gint rem = version;
  for (gint i = 0; i < 12; i++)
    rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
  gint bits = (version << 12) | rem;
  for (gint i = 0; i < 18; i++)
    {
      gboolean dark = ((bits >> i) & 1) != 0;
      gint a = size - 11 + (i % 3);
      gint b = i / 3;
      set_function_module (mat, is_func, size, a, b, dark);
      set_function_module (mat, is_func, size, b, a, dark);
    }
}

static void
append_bits (guint8 *buf, gint *bit_pos, guint val, gint nbits)
{
  for (gint i = nbits - 1; i >= 0; i--)
    {
      if ((val >> i) & 1)
        buf[*bit_pos / 8] |= (guint8) (1 << (7 - (*bit_pos % 8)));
      (*bit_pos)++;
    }
}

gboolean
nd_qr_encode (const gchar *text, guint8 *out_modules, gint *out_size)
{
  if (!text || !*text || !out_modules || !out_size)
    return FALSE;

  gsize len = strlen (text);
  const QrVersionSpec *spec = NULL;
  for (gsize i = 0; i < G_N_ELEMENTS (qr_specs_m); i++)
    {
      gint total_data = qr_specs_m[i].g1_blocks * qr_specs_m[i].g1_data +
                        qr_specs_m[i].g2_blocks * qr_specs_m[i].g2_data;
      gint count_bits = qr_specs_m[i].version <= 9 ? 8 : 16;
      gint needed_bits = 4 + count_bits + (gint) len * 8;
      if (needed_bits <= total_data * 8)
        {
          spec = &qr_specs_m[i];
          break;
        }
    }
  if (!spec)
    return FALSE;

  gint version = spec->version;
  gint size = 17 + 4 * version;
  gint total_data = spec->g1_blocks * spec->g1_data + spec->g2_blocks * spec->g2_data;

  guint8 data_cw[512] = { 0 };
  gint bit_pos = 0;
  append_bits (data_cw, &bit_pos, 0x4, 4); /* Byte mode */
  append_bits (data_cw, &bit_pos, (guint) len, version <= 9 ? 8 : 16);
  for (gsize i = 0; i < len; i++)
    append_bits (data_cw, &bit_pos, (guint8) text[i], 8);

  /* Terminator (up to 4 zero bits) */
  gint rem_bits = total_data * 8 - bit_pos;
  if (rem_bits > 4)
    rem_bits = 4;
  bit_pos += rem_bits;
  if (bit_pos % 8 != 0)
    bit_pos += 8 - (bit_pos % 8);

  /* Pad bytes 0xEC, 0x11 */
  gint byte_pos = bit_pos / 8;
  guint8 pad = 0xEC;
  while (byte_pos < total_data)
    {
      data_cw[byte_pos++] = pad;
      pad = (pad == 0xEC) ? 0x11 : 0xEC;
    }

  /* Split into blocks and compute Reed-Solomon EC */
  gint num_blocks = spec->g1_blocks + spec->g2_blocks;
  guint8 block_data[8][64];
  guint8 block_ec[8][32];
  gint block_len[8];
  gint off = 0;
  gint max_data_len = 0;

  for (gint b = 0; b < num_blocks; b++)
    {
      gint blen = (b < spec->g1_blocks) ? spec->g1_data : spec->g2_data;
      block_len[b] = blen;
      if (blen > max_data_len)
        max_data_len = blen;
      memcpy (block_data[b], data_cw + off, blen);
      off += blen;
      rs_compute_ec (block_data[b], blen, spec->ec_per_block, block_ec[b]);
    }

  /* Interleave data + EC codewords */
  guint8 final_cw[512];
  gint cw_idx = 0;
  for (gint i = 0; i < max_data_len; i++)
    for (gint b = 0; b < num_blocks; b++)
      if (i < block_len[b])
        final_cw[cw_idx++] = block_data[b][i];
  for (gint i = 0; i < spec->ec_per_block; i++)
    for (gint b = 0; b < num_blocks; b++)
      final_cw[cw_idx++] = block_ec[b][i];

  /* Build matrix */
  guint8 is_func[ND_QR_MAX_SIZE * ND_QR_MAX_SIZE] = { 0 };
  memset (out_modules, 0, (gsize) size * (gsize) size);

  draw_finder (out_modules, is_func, size, 0, 0);
  draw_finder (out_modules, is_func, size, 0, size - 7);
  draw_finder (out_modules, is_func, size, size - 7, 0);

  /* Timing patterns */
  for (gint i = 8; i < size - 8; i++)
    {
      set_function_module (out_modules, is_func, size, 6, i, (i % 2) == 0);
      set_function_module (out_modules, is_func, size, i, 6, (i % 2) == 0);
    }

  /* Alignment patterns */
  for (gint i = 0; i < 3 && align_coords[version][i] != 0; i++)
    {
      for (gint j = 0; j < 3 && align_coords[version][j] != 0; j++)
        {
          gint r = align_coords[version][i];
          gint c = align_coords[version][j];
          if ((r <= 8 && c <= 8) || (r <= 8 && c >= size - 8) || (r >= size - 8 && c <= 8))
            continue;
          draw_alignment (out_modules, is_func, size, r, c);
        }
    }

  /* Dark module & format/version reservations */
  set_function_module (out_modules, is_func, size, 4 * version + 9, 8, TRUE);
  draw_format_bits (out_modules, is_func, size, 0);
  draw_version_bits (out_modules, is_func, size, version);

  /* Place data bits in zigzag columns and apply Mask 0: (r + c) % 2 == 0 */
  gint bit_idx = 0;
  gint total_bits = cw_idx * 8;
  for (gint right = size - 1; right >= 1; right -= 2)
    {
      if (right == 6)
        right = 5;
      for (gint vert = 0; vert < size; vert++)
        {
          gboolean upward = ((right + 1) & 2) == 0;
          gint r = upward ? (size - 1 - vert) : vert;
          for (gint j = 0; j < 2; j++)
            {
              gint c = right - j;
              if (is_func[r * size + c])
                continue;
              gboolean dark = FALSE;
              if (bit_idx < total_bits)
                {
                  dark = ((final_cw[bit_idx / 8] >> (7 - (bit_idx % 8))) & 1) != 0;
                  bit_idx++;
                }
              if (((r + c) % 2) == 0)
                dark = !dark;
              out_modules[r * size + c] = dark ? 1 : 0;
            }
        }
    }

  *out_size = size;
  return TRUE;
}

struct _NdQrWidget
{
  GtkDrawingArea parent_instance;

  gchar   *text;
  guint8   modules[ND_QR_MAX_SIZE * ND_QR_MAX_SIZE];
  gint     size;
  gboolean valid;
};

G_DEFINE_TYPE (NdQrWidget, nd_qr_widget, GTK_TYPE_DRAWING_AREA)

static void
draw_qr (GtkDrawingArea *area,
         cairo_t        *cr,
         int             width,
         int             height,
         gpointer        user_data)
{
  NdQrWidget *self = ND_QR_WIDGET (area);
  gint side = MIN (width, height);
  gdouble x0 = (width - side) / 2.0;
  gdouble y0 = (height - side) / 2.0;

  /* Always draw a crisp white background card for reliable camera scanning. */
  gdouble radius = 12.0;
  cairo_new_sub_path (cr);
  cairo_arc (cr, x0 + side - radius, y0 + radius, radius, -G_PI / 2.0, 0);
  cairo_arc (cr, x0 + side - radius, y0 + side - radius, radius, 0, G_PI / 2.0);
  cairo_arc (cr, x0 + radius, y0 + side - radius, radius, G_PI / 2.0, G_PI);
  cairo_arc (cr, x0 + radius, y0 + radius, radius, G_PI, 3.0 * G_PI / 2.0);
  cairo_close_path (cr);
  cairo_set_source_rgb (cr, 1.0, 1.0, 1.0);
  cairo_fill (cr);

  if (!self->valid || self->size <= 0)
    return;

  const gint quiet = 4;
  gint total = self->size + 2 * quiet;
  gdouble mod = (gdouble) side / (gdouble) total;
  /* Slight overlap (+0.25) avoids hairline anti-aliasing seams between dark modules. */
  cairo_set_source_rgb (cr, 0.07, 0.07, 0.09);
  for (gint r = 0; r < self->size; r++)
    {
      for (gint c = 0; c < self->size; c++)
        {
          if (!self->modules[r * self->size + c])
            continue;
          cairo_rectangle (cr,
                           x0 + (c + quiet) * mod,
                           y0 + (r + quiet) * mod,
                           mod + 0.25,
                           mod + 0.25);
        }
    }
  cairo_fill (cr);
}

void
nd_qr_widget_set_text (NdQrWidget *self, const gchar *text)
{
  g_return_if_fail (ND_IS_QR_WIDGET (self));
  g_free (self->text);
  self->text = g_strdup (text);
  self->valid = (text && *text) ? nd_qr_encode (text, self->modules, &self->size) : FALSE;
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

const gchar *
nd_qr_widget_get_text (NdQrWidget *self)
{
  g_return_val_if_fail (ND_IS_QR_WIDGET (self), NULL);
  return self->text;
}

static void
nd_qr_widget_finalize (GObject *object)
{
  NdQrWidget *self = ND_QR_WIDGET (object);
  g_free (self->text);
  G_OBJECT_CLASS (nd_qr_widget_parent_class)->finalize (object);
}

static void
nd_qr_widget_class_init (NdQrWidgetClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_qr_widget_finalize;
}

static void
nd_qr_widget_init (NdQrWidget *self)
{
  gtk_drawing_area_set_content_width (GTK_DRAWING_AREA (self), 192);
  gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (self), 192);
  gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (self), draw_qr, NULL, NULL);
}

GtkWidget *
nd_qr_widget_new (void)
{
  return g_object_new (ND_TYPE_QR_WIDGET, NULL);
}
