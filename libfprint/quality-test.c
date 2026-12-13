// SPDX-License-Identifier: LGPL-2.1-or-later
#include <glib-unix.h>
#include <libfprint/fprint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>

static gboolean
cancel_operation (gpointer data)
{
  g_cancellable_cancel (data);
  return G_SOURCE_CONTINUE;
}

static gboolean
is_brisk (FpDevice *device)
{
  return g_str_equal (fp_device_get_driver (device), "fte4800_t15aa_brisk");
}

static guint
minutiae_count (FpPrint *print)
{
  FpImage *image = print ? fp_print_get_image (print) : NULL;
  GPtrArray *points = image ? fp_image_get_minutiae (image) : NULL;
  return points ? points->len : 0;
}

static void
print_progress (FpDevice *device, gint stage, FpPrint *print, gpointer data, GError *error)
{
  if (error)
    g_print ("Enroll retry at %d/%d: %s\n", stage,
             fp_device_get_nr_enroll_stages (device), error->message);
  else if (is_brisk (device))
    g_print ("BRISK enroll accepted: %d/%d\n", stage, fp_device_get_nr_enroll_stages (device));
  else
    g_print ("Enroll accepted: %d/%d (%u minutiae)\n", stage,
             fp_device_get_nr_enroll_stages (device), minutiae_count (print));
}

static void
print_touch (FpDevice *device, GParamSpec *pspec, gpointer data)
{
  FpFingerStatusFlags status = fp_device_get_finger_status (device);
  if ((status & FP_FINGER_STATUS_PRESENT) && (status & FP_FINGER_STATUS_NEEDED))
    g_print ("Finger detected; hold briefly until told to lift.\n");
  else if (status & FP_FINGER_STATUS_PRESENT)
    g_print ("Lift your finger.\n");
  else if (status & FP_FINGER_STATUS_NEEDED)
    g_print ("Touch the reader.\n");
}

static void
print_match (FpDevice *device, FpPrint *match, FpPrint *print, gpointer data, GError *error)
{
  if (error)
    g_print ("Scan retry: %s\n", error->message);
  else if (!is_brisk (device))
    g_print ("Verification sample: %u minutiae\n", minutiae_count (print));
}

static gboolean
run_trials (FpDevice *device, FpPrint *enrolled, GCancellable *cancel)
{
  unsigned int same_matches = 0, other_matches = 0;
  unsigned int same_trials = 0, other_trials = 0, retries = 0;
  gboolean all_ok = TRUE;

  for (unsigned int i = 0; i < 5; i++)
    {
      gboolean same = i < 3, match = FALSE;
      g_autoptr(GError) error = NULL;
      g_print ("\nVerify %u/5: use %s.\n", i + 1, same ? "the enrolled finger" : "a different finger");
      guint timer = g_timeout_add_seconds (30, cancel_operation, cancel);
      gboolean ok = fp_device_verify_sync (device, enrolled, cancel, print_match, NULL,
                                           &match, NULL, &error);
      g_source_remove (timer);
      if (!ok)
        {
          if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED) ||
              !error || error->domain != FP_DEVICE_RETRY)
            {
              g_printerr ("Verify stopped: %s\n", error ? error->message : "no valid result");
              all_ok = FALSE;
              break;
            }
          retries++;
          continue;
        }
      if (same)
        {
          same_trials++;
          same_matches += match;
        }
      else
        {
          other_trials++;
          other_matches += match;
        }
      g_print ("Result: %s\n", match ? "MATCH" : "NO MATCH");
    }

  g_print ("\nSame finger matches: %u/%u; different finger matches: %u/%u; scan retries: %u\n",
           same_matches, same_trials, other_matches, other_trials, retries);
  g_print ("This small test is not a security or accuracy certification.\n");
  return all_ok && same_trials == 3 && same_matches == 3 && other_trials == 2 && other_matches == 0;
}

static FpPrint *
roundtrip (FpPrint *print, GError **error)
{
  g_autofree guchar *bytes = NULL;
  gsize len = 0;
  if (!fp_print_serialize (print, &bytes, &len, error))
    return NULL;
  FpPrint *copy = fp_print_deserialize (bytes, len, error);
  explicit_bzero (bytes, len);
  return copy;
}

int
main (void)
{
  g_autoptr(GCancellable) cancel = g_cancellable_new ();
  g_autoptr(GError) error = NULL;
  g_autoptr(FpContext) context = NULL;
  FpDevice *device = NULL;
  int status = 2;

  if (prctl (PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) < 0)
    {
      perror ("Disable core dumps");
      return 2;
    }
  setvbuf (stdout, NULL, _IOLBF, 0);
  context = fp_context_new ();
  GPtrArray *devices = fp_context_get_devices (context);
  for (guint i = 0; i < devices->len; i++)
    {
      FpDevice *candidate = g_ptr_array_index (devices, i);
      if (is_brisk (candidate) || g_str_equal (fp_device_get_driver (candidate), "fte4800_t15aa"))
        {
          device = candidate;
          break;
        }
    }
  if (!device)
    {
      g_printerr ("No MEGABOOK T15AA with the test driver; use install.sh --probe --libfprint-test or --probe --libfprint-brisk.\n");
      return 2;
    }

  guint sigint = g_unix_signal_add (SIGINT, cancel_operation, cancel);
  if (!fp_device_open_sync (device, cancel, &error))
    g_printerr ("Cannot open reader: %s\n", error->message);
  else
    {
      g_signal_connect (device, "notify::finger-status", G_CALLBACK (print_touch), NULL);
      g_print ("%s, RAM-only enrollment (%d stages). Use one finger at the same angle; lift between touches.\n",
               is_brisk (device) ? "libfprint BRISK" : "libfprint NBIS",
               fp_device_get_nr_enroll_stages (device));
      g_autoptr(FpPrint) blank = g_object_ref_sink (fp_print_new (device));
      guint timer = g_timeout_add_seconds (120, cancel_operation, cancel);
      g_autoptr(FpPrint) enrolled = fp_device_enroll_sync (device, blank, cancel, print_progress,
                                                        NULL, &error);
      g_source_remove (timer);
      if (!enrolled)
        g_printerr ("Enrollment stopped: %s\n", error ? error->message : "no print produced");
      else if (is_brisk (device))
        {
          g_autoptr(FpPrint) restored = roundtrip (enrolled, &error);
          if (!restored)
            g_printerr ("Template round-trip failed: %s\n", error ? error->message : "invalid template");
          else
            {
              g_clear_object (&enrolled);
              g_print ("Template round-trip in RAM succeeded.\n");
              status = run_trials (device, restored, cancel) ? 0 : 1;
            }
        }
      else
        status = run_trials (device, enrolled, cancel) ? 0 : 1;

      g_clear_error (&error);
      if (!fp_device_close_sync (device, NULL, &error))
        {
          g_printerr ("Closing reader failed: %s\n", error->message);
          status = 2;
        }
    }
  g_source_remove (sigint);
  return status;
}
