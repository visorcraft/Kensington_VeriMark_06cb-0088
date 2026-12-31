/*
 * test-capture-builder.c — capture programs built from the skeleton and a
 * calibration (validity-capture-builder.c).
 *
 * Synthetic calibrations (fixed seeds) must give exactly the programs the
 * code produced when it was verified against the full upstream template and
 * the Windows driver (SHA-256 values below). Run with --print-golden to show
 * the current values after an intended change.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "drivers_api.h"
#include "validity.h"

#include <stdio.h>

/* Command-entry-point tests run without a device or pairing cache. */
ValiditySession *
validity_device_get_session (FpDevice *dev)
{
  g_assert_not_reached ();
}

gboolean
validity_pairing_has_enroll_hostpart_blob (void)
{
  return FALSE;
}

guint8 *
validity_pairing_load_enroll_hostpart_blob (gsize *out_len, GError **error)
{
  g_assert_not_reached ();
}

static gint failures;

#define CHECK(cond, ...) G_STMT_START {                       \
    if (cond) { printf ("ok   "); }                           \
    else      { printf ("FAIL "); failures++; }               \
    printf (__VA_ARGS__); printf ("\n");                      \
  } G_STMT_END

/* sha256 of {cal1, cal2, capture} for seeds 1..3. Identical for the old
 * builder with the full 18869-byte upstream template (commit 6d0ebf0^) and
 * the current skeleton. */
static const gchar *golden[3][3] = {
  { "fc8d4c0119859e2fa359d0aad4f8d0045cf55900ad2d254096894381b53599f2",
    "2f328e4f037aa0be39cb8b853f8bf0a9bc22b0b2b10d851efd4ec51c84a551db",
    "066b2b5dcb4e9d4ea1cede9cf552699098297cf21812620539c637d35b655895" },
  { "b2178b09666fd54009d0f6a73bf7128f7a68f5ca5658f385363b1532e9bdfbf5",
    "60cc28bb05dfe1e2cb936b72ad9d7c3127edca5c61ef513a292dbc248b82eee9",
    "03e54d5433530615cdcca1932faff0a64ca5723a22968e2a287d1ce7e0aa037e" },
  { "0b66414a7779a5127329136b8b41f8ad27f816a73d2fbfa6a4ac1fa8a6d73277",
    "16da3771e2bc2f18bd49ef1191416785062c9dfc6b1cee79ff8a6ca348ecb7e5",
    "b3e63e783b62a4c546240bc993d811ea9dca23718191aebddfd43497d8c267e9" },
};

static guint32
xs (guint32 *s)
{
  *s ^= *s << 13;
  *s ^= *s >> 17;
  *s ^= *s << 5;
  return *s;
}

/* Synthetic trim with a known range, frame and baseline around mid grey. */
static void
synth_calibration (ValidityCalibration *cal, guint32 seed, gint trim_spread)
{
  guint32 s = seed * 747796405u + 1;

  memset (cal, 0, sizeof (*cal));
  for (gint i = 0; i < VALIDITY_CAL_TRIM_LEN; i++)
    cal->trim[i] = (guint8) (110 + xs (&s) % (guint32) (trim_spread + 1));
  cal->trim[0] = 110;
  cal->trim[1] = (guint8) (110 + trim_spread);
  for (gint i = 0; i < VALIDITY_CAL_FRAME_LEN; i++)
    {
      cal->frame[i] = (guint8) (108 + xs (&s) % 40);
      cal->baseline[i] = (guint8) (108 + xs (&s) % 40);
    }
  cal->have_baseline = TRUE;
  cal->valid = TRUE;
}

static gchar *
build_hash (const ValidityCalibration *cal, ValidityCalProgram kind, gsize *len)
{
  g_autoptr(GError) e = NULL;
  g_autofree guint8 *p = validity_cal_build_from_template (cal, kind, len, &e);

  if (p == NULL)
    return NULL;
  return g_compute_checksum_for_data (G_CHECKSUM_SHA256, p, *len);
}

/* Walk the wire records and independently unpack both copies. */
static gboolean
check_transform (const guint8 *cmd, gsize len, const guint8 *trim,
                 guint bits, guint size, gboolean capture)
{
  static const guint8 tail[12] = { [9] = 0x0c };
  guint copy = 4 + 7 * bits;
  guint8 mn = 255;
  for (guint i = 0; i < VALIDITY_CAL_TRIM_LEN; i++)
    mn = MIN (mn, trim[i]);

  for (gsize off = 5; off + 4 <= len; )
    {
      guint type = validity_le16 (cmd + off);
      guint n = validity_le16 (cmd + off + 2);
      const guint8 *p = cmd + off + 4;

      off += 4 + n;
      if (off > len)
        return FALSE;
      if (type != 0x43)
        continue;
      if (n != size || n < 60 + 2 * copy + sizeof tail)
        return FALSE;
      for (guint j = 0; j < 2; j++)
        {
          const guint8 *q = p + 60 + j * copy;
          if (q[0] != 8 + bits - 1 || q[1] != mn || q[2] || q[3])
            return FALSE;
          for (guint i = 0; i < VALIDITY_CAL_TRIM_LEN; i++)
            {
              guint pos = i * bits;
              guint value = q[4 + pos / 8];
              if (pos % 8 + bits > 8)
                value |= (guint) q[5 + pos / 8] << 8;
              if (q[1] + ((value >> (pos % 8)) & ((1u << bits) - 1)) != trim[i])
                return FALSE;
            }
        }
      if (memcmp (p + 60 + 2 * copy, tail, sizeof tail) != 0)
        return FALSE;
      for (guint i = 60 + 2 * copy + sizeof tail; i < n; i++)
        if (p[i] != 0)
          return FALSE;
      if (!capture)
        return off == len;
      return off + 4 <= len && validity_le16 (cmd + off) == 0x48 &&
             off + 4 + validity_le16 (cmd + off + 2) == len;
    }
  return FALSE;
}

int
main (int argc, char **argv)
{
  static const ValidityCalProgram kinds[3] = {
    VALIDITY_CAL_PROG_CAL1, VALIDITY_CAL_PROG_CAL2, VALIDITY_CAL_PROG_CAPTURE
  };
  static const gsize lens[3] = { 1917, 10269, 18869 };
  gboolean print_golden = argc > 1 && g_str_equal (argv[1], "--print-golden");
  g_autofree gchar *dir = g_dir_make_tmp ("validity-cal-XXXXXX", NULL);
  ValidityCalibration cal;

  g_setenv ("TEST_STORAGE_DIR", dir, TRUE);
  g_unsetenv ("VALIDITY0088_EXPERIMENTAL_TRIM5");

  for (gint seed = 1; seed <= 3; seed++)
    {
      synth_calibration (&cal, seed, 25);
      for (gint k = 0; k < 3; k++)
        {
          gsize len = 0;
          g_autofree gchar *h = build_hash (&cal, kinds[k], &len);
          if (print_golden)
            {
              printf ("seed %d kind %d: \"%s\"\n", seed, k, h ? h : "NULL");
              continue;
            }
          CHECK (h && len == lens[k] && g_str_equal (h, golden[seed - 1][k]),
                 "program %s, calibration %d: %zu B, checksum %.12s… as verified",
                 k == 0 ? "calibration 1" : k == 1 ? "calibration 2" : "capture", seed, len, h ? h : "-");
        }
    }
  if (print_golden)
    return 0;

  /* Exercise both sides of the 5/6-bit boundary and a shorter record. */
  static const struct { guint spread, bits, size; } cases[] = {
    { 15, 4, 136 }, { 31, 5, 152 }, { 32, 6, 164 }, { 63, 6, 164 }, { 64, 7, 180 }
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++)
    {
      synth_calibration (&cal, 9, cases[i].spread);
      for (guint k = 0; k < G_N_ELEMENTS (kinds); k++)
        {
          gsize len = 0;
          g_autoptr(GError) e = NULL;
          g_autofree guint8 *cmd = validity_cal_build_from_template (&cal, kinds[k], &len, &e);
          CHECK (cmd && len == lens[k] - 152 + cases[i].size &&
                 check_transform (cmd, len, cal.trim, cases[i].bits, cases[i].size,
                                  kinds[k] == VALIDITY_CAL_PROG_CAPTURE),
                 "spread %u, program %u: %zu B, %u-bit trim and intact transform tail",
                 cases[i].spread, k, len, cases[i].bits);
        }
    }

  /* validity_capture_build: no calibration -> error, then from calibration.bin */
  {
    g_autoptr(GError) e = NULL;
    gsize len = 0;
    g_autofree guint8 *cmd = validity_capture_build (NULL, VALIDITY_CAPTURE_MODE_ENROLL, &len, &e);
    CHECK (cmd == NULL && e && strstr (e->message, "calibration"),
           "capture without calibration.bin fails with a calibration error");
  }
  {
    g_autoptr(GError) e = NULL;
    g_autofree guint8 *c1 = NULL, *c2 = NULL;
    gsize l1 = 0, l2 = 0;
    ValidityCalibration back;

    synth_calibration (&cal, 2, 25);
    CHECK (validity_cal_save (&cal, &e), "calibration.bin written");
    CHECK (validity_cal_load (&back, &e) && memcmp (back.trim, cal.trim, sizeof cal.trim) == 0 &&
           memcmp (back.frame, cal.frame, sizeof cal.frame) == 0 &&
           memcmp (back.baseline, cal.baseline, sizeof cal.baseline) == 0,
           "calibration.bin read back unchanged");
    c1 = validity_capture_build (NULL, VALIDITY_CAPTURE_MODE_IDENTIFY, &l1, &e);
    c2 = validity_capture_build (NULL, VALIDITY_CAPTURE_MODE_ENROLL, &l2, &e);
    CHECK (c1 && c2 && l1 == 18869 && l2 == 18869 && c1[0] == 0x02,
           "capture program 18869 B, opcode 0x02");
    CHECK (c1 && c2 && c1[0x6d5] == 0x02 && c2[0x6d5] == 0x23 && memcmp (c1, c2, 0x6d5) == 0 &&
           memcmp (c1 + 0x6d6, c2 + 0x6d6, l1 - 0x6d6) == 0,
           "capture mode byte at 0x6d5 (0x02 identify / 0x23 enroll), rest identical");
  }

  /* Reporter-style range 114..147: default remains lossless, experimental
   * calibration uses a bounded adjusted trim without replacing the cache. */
  {
    ValidityCalibration original, adjusted, back;
    g_autoptr(GError) e = NULL;
    synth_calibration (&original, 7, 33);
    for (guint i = 0; i < VALIDITY_CAL_TRIM_LEN; i++)
      original.trim[i] += 4;
    adjusted = original;
    CHECK (validity_cal_prepare_trim (adjusted.trim, &e) &&
           memcmp (adjusted.trim, original.trim, sizeof original.trim) == 0,
           "default preserves all 6-bit trim values");
    CHECK (validity_cal_save (&original, &e), "lossless 6-bit cache saved");
    g_setenv ("VALIDITY0088_EXPERIMENTAL_TRIM5", "1", TRUE);
    CHECK (!validity_cal_load (&back, NULL), "experimental cache starts absent");
    CHECK (validity_cal_prepare_trim (adjusted.trim, &e), "experimental range 33 is supported");
    guint max_delta = 0, mn = 255, mx = 0;
    for (guint i = 0; i < VALIDITY_CAL_TRIM_LEN; i++)
      {
        max_delta = MAX (max_delta, (guint) ABS ((gint) adjusted.trim[i] - original.trim[i]));
        mn = MIN (mn, adjusted.trim[i]);
        mx = MAX (mx, adjusted.trim[i]);
      }
    CHECK (mx - mn == 31 && max_delta <= 2, "trim fits five bits; max delta <= 2");
    for (guint k = 0; k < G_N_ELEMENTS (kinds); k++)
      {
        gsize len = 0;
        g_autofree guint8 *cmd = validity_cal_build_from_template (&adjusted, kinds[k], &len, &e);
        CHECK (cmd && len == lens[k] && check_transform (cmd, len, adjusted.trim, 5, 152,
                                                       kinds[k] == VALIDITY_CAL_PROG_CAPTURE),
               "experimental program %u matches 5-bit size and effective trim", k);
      }
    CHECK (validity_cal_save (&adjusted, &e) && validity_cal_load (&back, &e) &&
           memcmp (back.trim, adjusted.trim, sizeof back.trim) == 0,
           "experimental cache round trips effective trim independently");
    {
      gsize len = 0;
      g_autofree guint8 *cmd = validity_capture_build (NULL, VALIDITY_CAPTURE_MODE_ENROLL, &len, &e);
      CHECK (cmd && len == 18869 && cmd[0x6d5] == 0x23 &&
             check_transform (cmd, len, adjusted.trim, 5, 152, TRUE),
             "real enrollment builder uses cached experimental trim");
    }
    g_unsetenv ("VALIDITY0088_EXPERIMENTAL_TRIM5");
    CHECK (validity_cal_load (&back, &e) && memcmp (back.trim, original.trim, sizeof back.trim) == 0,
           "unsetting experiment restores original lossless cache");
    {
      gsize len = 0;
      g_autofree guint8 *cmd = validity_capture_build (NULL, VALIDITY_CAPTURE_MODE_ENROLL, &len, &e);
      CHECK (cmd && len == 18881 && cmd[0x6d5] == 0x23 &&
             check_transform (cmd, len, original.trim, 6, 164, TRUE),
             "lossless enrollment builder retains complete 6-bit trim");
    }
    g_setenv ("VALIDITY0088_EXPERIMENTAL_TRIM5", "1", TRUE);
    memset (adjusted.trim, 114, sizeof adjusted.trim);
    adjusted.trim[0] = 147;
    CHECK (validity_cal_prepare_trim (adjusted.trim, &e) &&
           adjusted.trim[0] == 145 && adjusted.trim[1] == 114,
           "minimum squared error preserves the common extreme");
    synth_calibration (&adjusted, 7, 34);
    original = adjusted;
    CHECK (!validity_cal_prepare_trim (adjusted.trim, &e) && e &&
           memcmp (adjusted.trim, original.trim, sizeof original.trim) == 0,
           "ranges wider than 33 rejected without changing values");
    g_clear_error (&e);
    g_unsetenv ("VALIDITY0088_EXPERIMENTAL_TRIM5");
  }

  /* Exercise the actual diagnostic override entry point with lossless
   * synthetic capture programs for every possible trim width. */
  {
    g_autofree gchar *path = g_build_filename (dir, "replay.bin", NULL);
    g_setenv ("VALIDITY0088_ENROLL_CAPTURE_CMD", path, TRUE);
    for (guint bits = 1; bits <= 8; bits++)
      {
        gsize len = 0, replay_len = 0;
        g_autoptr(GError) e = NULL;
        synth_calibration (&cal, 11, 0);
        memset (cal.trim, 0, sizeof cal.trim);
        cal.trim[1] = (1u << bits) - 1;
        g_autofree guint8 *cmd = validity_cal_build_from_template (
            &cal, VALIDITY_CAL_PROG_CAPTURE, &len, &e);
        CHECK (cmd && g_file_set_contents (path, (const gchar *) cmd, len, NULL),
               "write %u-bit capture fixture", bits);
        g_autofree guint8 *replay = validity_build_enroll_capture_command (
            NULL, VALIDITY_CAPTURE_MODE_ENROLL, &replay_len, &e);
        CHECK (cmd && replay && replay_len == len && memcmp (replay, cmd, len) == 0,
               "%u-bit capture replay is byte-identical (%zu B)", bits, len);
      }
    {
      static const struct { gsize len; guint8 opcode; } invalid[] = {
        { 0, 0 }, { 18880, 0x02 }, { 18881, 0x06 }
      };
      for (guint i = 0; i < G_N_ELEMENTS (invalid); i++)
        {
          g_autoptr(GError) e = NULL;
          g_autofree guint8 *bytes = g_malloc0 (MAX (invalid[i].len, 1));
          bytes[0] = invalid[i].opcode;
          g_assert_true (g_file_set_contents (path, (const gchar *) bytes,
                                             invalid[i].len, NULL));
          gsize len = 0;
          g_autofree guint8 *replay = validity_build_enroll_capture_command (
              NULL, VALIDITY_CAPTURE_MODE_IDENTIFY, &len, &e);
          CHECK (!replay && g_error_matches (e, G_IO_ERROR, G_IO_ERROR_INVALID_DATA),
                 "reject malformed capture replay (%zu B, opcode 0x%02x)",
                 invalid[i].len, invalid[i].opcode);
        }
    }
    g_unsetenv ("VALIDITY0088_ENROLL_CAPTURE_CMD");

    /* Host-part replay still requires its original exact length/opcode. */
    g_setenv ("VALIDITY0088_ENROLL_HOSTPART_CMD", path, TRUE);
    {
      g_autoptr(GError) e = NULL;
      g_autofree guint8 *bytes = g_malloc0 (10502);
      bytes[0] = 0x06;
      gsize len = 0;
      g_assert_true (g_file_set_contents (path, (const gchar *) bytes, 10501, NULL));
      g_autofree guint8 *replay = validity_build_enroll_hostpart_command (&len, &e);
      CHECK (replay && len == 10501 && memcmp (replay, bytes, len) == 0,
             "host-part replay retains exact 10501 B shape");
      g_clear_pointer (&replay, g_free);
      g_clear_error (&e);
      g_assert_true (g_file_set_contents (path, (const gchar *) bytes, 10502, NULL));
      replay = validity_build_enroll_hostpart_command (&len, &e);
      CHECK (!replay && g_error_matches (e, G_IO_ERROR, G_IO_ERROR_INVALID_DATA),
             "host-part replay rejects different length");
    }
    g_unsetenv ("VALIDITY0088_ENROLL_HOSTPART_CMD");
  }

  printf ("%s: %d failure(s)\n", failures ? "FAILED" : "passed", failures);
  return failures != 0;
}
