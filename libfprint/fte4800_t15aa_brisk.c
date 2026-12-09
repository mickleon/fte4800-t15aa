// SPDX-License-Identifier: LGPL-2.1-or-later
#define FP_COMPONENT "fte4800_t15aa_brisk"
#include "fte4800-wire.h"
#include "fte4800-brisk-upstream/libfprint/drivers/fte3600/include/fte3600_auth.h"

#include <string.h>
#include <unistd.h>

enum { MAX_GALLERY = 32, MAX_ENROLL_TOUCHES = 24 };
typedef enum { PREPARE, PRESS, SAMPLE, RELEASE } Step;

static const Fte3600AuthIdentity identity = {
  .backend_model = 0x9368, .chip_id = 0x9368, .width = WIDTH, .height = HEIGHT,
  .processing_version = FTE3600_AUTH_PROCESSING_VERSION,
};

static const FpIdEntry ids[] = {
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_SPIDEV, .spi_acpi_id = "FTE4800" },
  { .udev_types = 0 },
};

typedef struct {
  Step step;
  gboolean enrolling;
  Fte4800Wire wire;
  gint64 deadline;
  guint completed;
  guint touches;
  gint match_index;
  GError *retry;
  GBytes *encoded;
  GPtrArray *inputs;
  GPtrArray *templates;
  Fte3600AuthEnrollment *enrollment;
  guint8 previous[PIXELS];
} Operation;

struct _FpiDeviceFte4800T15aaBrisk {
  FpDevice parent;
  int fd;
  Operation *operation;
};

G_DECLARE_FINAL_TYPE (FpiDeviceFte4800T15aaBrisk, fpi_device_fte4800_t15aa_brisk,
                      FPI, DEVICE_FTE4800_T15AA_BRISK, FpDevice)
G_DEFINE_TYPE (FpiDeviceFte4800T15aaBrisk, fpi_device_fte4800_t15aa_brisk, FP_TYPE_DEVICE)

static void start_step (FpDevice *device, Step step);

static void
release_operation (Operation *op)
{
  explicit_bzero (op->previous, sizeof (op->previous));
  g_clear_error (&op->retry);
  g_clear_pointer (&op->encoded, g_bytes_unref);
  g_clear_pointer (&op->inputs, g_ptr_array_unref);
  g_clear_pointer (&op->templates, g_ptr_array_unref);
  g_clear_pointer (&op->enrollment, fte3600_auth_enrollment_free);
  g_free (op);
}

static void
sensor_open (FpDevice *device)
{
  FpiDeviceFte4800T15aaBrisk *self = FPI_DEVICE_FTE4800_T15AA_BRISK (device);
  g_autoptr(GError) error = NULL;
  self->fd = fte4800_open (device, &error);
  fpi_device_open_complete (device, g_steal_pointer (&error));
}

static void
sensor_close (FpDevice *device)
{
  FpiDeviceFte4800T15aaBrisk *self = FPI_DEVICE_FTE4800_T15AA_BRISK (device);
  g_assert (!self->operation);
  close (self->fd);
  self->fd = -1;
  fpi_device_close_complete (device, NULL);
}

static gboolean
is_cancelled (gpointer data)
{
  return g_cancellable_is_cancelled (data);
}

static gboolean
alive (Operation *op, GCancellable *cancel, GError **error)
{
  if (!fte4800_wire_alive (&op->wire, cancel, error))
    return FALSE;
  if (g_get_monotonic_time () >= op->deadline)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "FT9368 operation timed out");
      return FALSE;
    }
  return TRUE;
}

static gboolean
prepare (Operation *op, GCancellable *cancel, GError **error)
{
  if (!op->enrolling)
    {
      op->templates = g_ptr_array_new_with_free_func ((GDestroyNotify) fte3600_auth_template_free);
      for (guint i = 0; i < op->inputs->len; i++)
        {
          g_autoptr(Fte3600AuthTemplate) print =
            fte3600_auth_template_decode_full (g_ptr_array_index (op->inputs, i),
                                               is_cancelled, cancel, error);
          if (!print)
            return FALSE;
          if (!fte3600_auth_identity_equal (fte3600_auth_template_identity (print), &identity))
            {
              *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "Wrong FT9368 template profile");
              return FALSE;
            }
          g_ptr_array_add (op->templates, g_steal_pointer (&print));
        }
    }
  return fte4800_qualify (&op->wire, cancel, error) &&
         fte4800_wait_contact (&op->wire, cancel, FALSE, error) &&
         fte4800_read_frame (&op->wire, cancel, op->previous, error);
}

static gboolean
report_matcher_retry (Operation *op, GError **error)
{
  if (!g_error_matches (*error, FTE3600_AUTH_ERROR, FTE3600_AUTH_LOW_QUALITY) &&
      !g_error_matches (*error, FTE3600_AUTH_ERROR, FTE3600_AUTH_DUPLICATE) &&
      !g_error_matches (*error, FTE3600_AUTH_ERROR, FTE3600_AUTH_INCONSISTENT))
    return FALSE;
  op->retry = fpi_device_retry_new_msg (FP_DEVICE_RETRY_GENERAL, "%s", (*error)->message);
  g_clear_error (error);
  return TRUE;
}

static gboolean
handle_pixels (Operation *op, const guint8 *pixels, GCancellable *cancel, GError **error)
{
  if (op->enrolling)
    {
      if (!fte3600_auth_enrollment_add_full (op->enrollment, pixels, PIXELS, WIDTH, &op->completed,
                                            is_cancelled, cancel, error))
        return report_matcher_retry (op, error);
      if (op->completed == FTE3600_AUTH_ENROLL_SAMPLES)
        {
          g_autoptr(Fte3600AuthTemplate) print = fte3600_auth_enrollment_finish (op->enrollment, error);
          if (!print)
            return FALSE;
          op->encoded = fte3600_auth_template_encode (print);
          if (!op->encoded)
            {
              *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "Could not encode FT9368 print");
              return FALSE;
            }
        }
    }
  else
    {
      g_autoptr(Fte3600AuthProbe) probe = fte3600_auth_probe_new_full (&identity, pixels, PIXELS, WIDTH,
                                                                    is_cancelled, cancel, error);
      if (!probe)
        return report_matcher_retry (op, error);
      Fte3600AuthMatch match;
      if (!fte3600_auth_identify_full (probe, op->templates, &op->match_index, &match,
                                      is_cancelled, cancel, error))
        return FALSE;
      if (op->match_index >= 0)
        op->encoded = g_bytes_ref (g_ptr_array_index (op->inputs, op->match_index));
      else
        op->encoded = fte3600_auth_probe_encode (probe);
      if (!op->encoded)
        {
          *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "Could not encode FT9368 scan result");
          return FALSE;
        }
    }
  return TRUE;
}

static gboolean
sample (Operation *op, GCancellable *cancel, GError **error)
{
  guint8 pixels[PIXELS];
  gboolean ok = fte4800_read_frame (&op->wire, cancel, pixels, error);
  if (ok)
    {
      if (!memcmp (pixels, op->previous, sizeof (pixels)) || !memcmp (pixels, pixels + 1, sizeof (pixels) - 1))
        op->retry = fpi_device_retry_new_msg (FP_DEVICE_RETRY_GENERAL, "Unchanged or empty frame; lift and try again");
      else
        {
          memcpy (op->previous, pixels, sizeof (pixels));
          ok = handle_pixels (op, pixels, cancel, error);
        }
    }
  explicit_bzero (pixels, sizeof (pixels));
  return ok;
}

static void
step_worker (GTask *task, gpointer device, gpointer data, GCancellable *cancel)
{
  Operation *op = data;
  g_autoptr(GError) error = NULL;
  gboolean ok = alive (op, cancel, &error);
  if (ok)
    switch (op->step)
      {
      case PREPARE: ok = prepare (op, cancel, &error); break;
      case PRESS: ok = fte4800_wait_contact (&op->wire, cancel, TRUE, &error); break;
      case SAMPLE: ok = sample (op, cancel, &error); break;
      case RELEASE: ok = fte4800_wait_contact (&op->wire, cancel, FALSE, &error); break;
      }
  if (ok && alive (op, cancel, &error))
    g_task_return_boolean (task, TRUE);
  else if (error)
    g_task_return_error (task, g_steal_pointer (&error));
  else
    g_task_return_error (task, fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
}

static void
set_raw_data (FpPrint *print, GBytes *payload)
{
  fpi_print_set_type (print, FPI_PRINT_RAW);
  fpi_print_set_device_stored (print, FALSE);
  g_object_set (print, "fpi-data", g_variant_new_from_bytes (G_VARIANT_TYPE ("ay"), payload, TRUE), NULL);
}

static void
finish (FpDevice *device, GError *error)
{
  FpiDeviceFte4800T15aaBrisk *self = FPI_DEVICE_FTE4800_T15AA_BRISK (device);
  Operation *op = g_steal_pointer (&self->operation);
  fpi_device_report_finger_status (device, FP_FINGER_STATUS_NONE);
  if (error)
    fpi_device_action_error (device, error);
  else if (op->enrolling)
    {
      FpPrint *print;
      fpi_device_get_enroll_data (device, &print);
      set_raw_data (print, op->encoded);
      fpi_device_enroll_complete (device, g_object_ref (print), NULL);
    }
  else
    {
      GPtrArray *gallery;
      FpPrint *scan = NULL;
      fpi_device_get_identify_data (device, &gallery);
      if (!op->retry)
        {
          scan = fp_print_new (device);
          set_raw_data (scan, op->encoded);
        }
      fpi_device_identify_report (device,
                                  op->match_index < 0 ? NULL : g_ptr_array_index (gallery, op->match_index),
                                  scan, g_steal_pointer (&op->retry));
      fpi_device_identify_complete (device, NULL);
    }
  release_operation (op);
}

static void
step_done (GObject *object, GAsyncResult *result, gpointer data)
{
  FpDevice *device = FP_DEVICE (object);
  Operation *op = FPI_DEVICE_FTE4800_T15AA_BRISK (device)->operation;
  GCancellable *cancel = fpi_device_get_cancellable (device);
  g_autoptr(GError) error = NULL;
  if (!g_task_propagate_boolean (G_TASK (result), &error) || !alive (op, cancel, &error))
    {
      finish (device, g_steal_pointer (&error));
      return;
    }
  switch (op->step)
    {
    case PREPARE:
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_NEEDED);
      start_step (device, PRESS);
      break;
    case PRESS:
      op->touches++;
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT);
      start_step (device, SAMPLE);
      break;
    case SAMPLE:
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_PRESENT);
      start_step (device, RELEASE);
      break;
    case RELEASE:
      if (!op->enrolling)
        {
          finish (device, NULL);
          break;
        }
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_NONE);
      fpi_device_enroll_progress (device, op->completed, NULL, g_steal_pointer (&op->retry));
      if (!alive (op, cancel, &error))
        finish (device, g_steal_pointer (&error));
      else if (op->encoded)
        finish (device, NULL);
      else if (op->touches >= MAX_ENROLL_TOUCHES)
        finish (device, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "FT9368 enrollment touch limit reached"));
      else
        {
          fpi_device_report_finger_status (device, FP_FINGER_STATUS_NEEDED);
          start_step (device, PRESS);
        }
      break;
    }
}

static void
start_step (FpDevice *device, Step step)
{
  Operation *op = FPI_DEVICE_FTE4800_T15AA_BRISK (device)->operation;
  op->step = step;
  g_autoptr(GTask) task = g_task_new (device, fpi_device_get_cancellable (device), step_done, NULL);
  g_task_set_task_data (task, op, NULL);
  /* A cancelled task must drain the worker and its synchronous SPI ioctl before close. */
  g_task_run_in_thread (task, step_worker);
}

static gboolean
save_inputs (FpDevice *device, Operation *op, GError **error)
{
  GPtrArray *gallery;
  fpi_device_get_identify_data (device, &gallery);
  if (gallery->len > MAX_GALLERY)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "FT9368 gallery exceeds 32 prints");
      return FALSE;
    }
  op->inputs = g_ptr_array_new_with_free_func ((GDestroyNotify) g_bytes_unref);
  for (guint i = 0; i < gallery->len; i++)
    {
      FpPrint *print = g_ptr_array_index (gallery, i);
      g_autoptr(GVariant) payload = NULL;
      if (fp_print_compatible (print, device) && fpi_print_get_type (print) == FPI_PRINT_RAW)
        g_object_get (print, "fpi-data", &payload, NULL);
      if (!payload || !g_variant_is_of_type (payload, G_VARIANT_TYPE ("ay")) ||
          g_variant_get_size (payload) > FTE3600_AUTH_MAX_TEMPLATE_BYTES)
        {
          *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "Invalid FT9368 template");
          return FALSE;
        }
      g_ptr_array_add (op->inputs, g_variant_get_data_as_bytes (payload));
    }
  return TRUE;
}

static void
sensor_action (FpDevice *device)
{
  FpiDeviceFte4800T15aaBrisk *self = FPI_DEVICE_FTE4800_T15AA_BRISK (device);
  g_autoptr(GError) error = NULL;
  g_assert (!self->operation);
  Operation *op = self->operation = g_new0 (Operation, 1);
  op->enrolling = fpi_device_get_current_action (device) == FPI_DEVICE_ACTION_ENROLL;
  op->wire.fd = self->fd;
  op->deadline = g_get_monotonic_time () + (op->enrolling ? 120 : 25) * G_USEC_PER_SEC;
  op->match_index = -1;
  if (fte4800_read_sleep_offset (&op->wire.sleep_offset, &error))
    {
      if (op->enrolling)
        op->enrollment = fte3600_auth_enrollment_new (&identity, &error);
      else
        save_inputs (device, op, &error);
    }
  if (error)
    finish (device, g_steal_pointer (&error));
  else
    start_step (device, PREPARE);
}

static void
fpi_device_fte4800_t15aa_brisk_init (FpiDeviceFte4800T15aaBrisk *self)
{
  self->fd = -1;
}

static void
fpi_device_fte4800_t15aa_brisk_class_init (FpiDeviceFte4800T15aaBriskClass *klass)
{
  FpDeviceClass *dev = FP_DEVICE_CLASS (klass);
  dev->id = "fte4800_t15aa_brisk";
  dev->full_name = "FocalTech FT9368 (TECNO MEGABOOK T15AA, BRISK)";
  dev->type = FP_DEVICE_TYPE_UDEV;
  dev->id_table = ids;
  dev->probe = fte4800_probe;
  dev->scan_type = FP_SCAN_TYPE_PRESS;
  dev->nr_enroll_stages = FTE3600_AUTH_ENROLL_SAMPLES;
  dev->open = sensor_open;
  dev->close = sensor_close;
  dev->enroll = sensor_action;
  dev->identify = sensor_action;
  // libfprint emulates verify via identify. Its default suspend path cancels active work.
  fpi_device_class_auto_initialize_features (dev);
}
