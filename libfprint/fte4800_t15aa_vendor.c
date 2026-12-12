// SPDX-License-Identifier: LGPL-2.1-or-later
#define FP_COMPONENT "fte4800_t15aa_vendor"
#include "fte4800-wire.h"
#include "vendor-protocol.h"

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

G_STATIC_ASSERT (PIXELS == (int) VENDOR_PIXELS);
enum { MAX_GALLERY = 10, MAX_TOUCHES = 28 };
typedef enum { PREPARE, PRESS, CAPTURE, RELEASE } Step;

typedef struct {
  Step step;
  Fte4800Wire wire;
  GSocket *socket;
  gint64 deadline;
  FpiDeviceAction action;
  guint accepted, reported, touches;
  gint match;
  GError *retry;
  GBytes *output;
  GPtrArray *inputs;
  guint8 previous[PIXELS];
} Operation;

struct _FpiDeviceFte4800T15aaVendor {
  FpDevice parent;
  int fd;
  Operation *op;
};
G_DECLARE_FINAL_TYPE (FpiDeviceFte4800T15aaVendor, fpi_device_fte4800_t15aa_vendor,
                      FPI, DEVICE_FTE4800_T15AA_VENDOR, FpDevice)
G_DEFINE_TYPE (FpiDeviceFte4800T15aaVendor, fpi_device_fte4800_t15aa_vendor, FP_TYPE_DEVICE)

static const FpIdEntry ids[] = {
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_SPIDEV, .spi_acpi_id = "FTE4800" },
  { .udev_types = 0 },
};

static void start_step (FpDevice *device, Step step);

static gboolean
fail (GError **error, const char *message)
{
  *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "%s", message);
  return FALSE;
}

static void
sensor_open (FpDevice *device)
{
  g_autoptr(GError) error = NULL;
  FPI_DEVICE_FTE4800_T15AA_VENDOR (device)->fd = fte4800_open (device, &error);
  fpi_device_open_complete (device, g_steal_pointer (&error));
}

static void
sensor_close (FpDevice *device)
{
  FpiDeviceFte4800T15aaVendor *self = FPI_DEVICE_FTE4800_T15AA_VENDOR (device);
  g_assert (!self->op);
  close (self->fd);
  self->fd = -1;
  fpi_device_close_complete (device, NULL);
}

static gboolean
alive (Operation *op, GCancellable *cancel, GError **error)
{
  return fte4800_wire_alive (&op->wire, cancel, error) &&
         (g_get_monotonic_time () < op->deadline || fail (error, "FT9368 operation timed out"));
}

typedef struct {
  GSocket *socket;
  GCancellable *cancel;
  gint64 deadline;
} Channel;

static gboolean
transfer (Channel *ch, void *data, gsize size, gboolean send, GError **error)
{
  guchar *p = data;
  while (size)
    {
      gint64 remaining = ch->deadline - g_get_monotonic_time ();
      if (remaining <= 0)
        return fail (error, "FT9368 matcher timed out");
      if (!g_socket_condition_timed_wait (ch->socket, send ? G_IO_OUT : G_IO_IN,
                                          remaining, ch->cancel, error))
        return FALSE;
      g_autoptr(GError) io_error = NULL;
      gssize n = send ? g_socket_send (ch->socket, (char *) p, size, ch->cancel, &io_error) :
                        g_socket_receive (ch->socket, (char *) p, size, ch->cancel, &io_error);
      if (n < 0 && g_error_matches (io_error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK))
        continue;
      if (n < 0)
        {
          g_propagate_error (error, g_steal_pointer (&io_error));
          return FALSE;
        }
      if (n == 0)
        return fail (error, "FT9368 matcher disconnected");
      size -= n;
      p += n;
    }
  return TRUE;
}

static gboolean
expect (Channel *ch, guint8 status, GError **error)
{
  guint8 reply[2];
  return transfer (ch, reply, sizeof (reply), FALSE, error) &&
         ((reply[0] == status && reply[1] == VENDOR_HINT_NONE) ||
          fail (error, "Unexpected FT9368 matcher response"));
}

static gboolean
connect_worker (Operation *op, GCancellable *cancel, GError **error)
{
  struct stat sb;
  if (lstat (VENDOR_SOCKET, &sb) < 0 || !S_ISSOCK (sb.st_mode) ||
      sb.st_uid != 0 || (sb.st_mode & 0777) != 0600)
    return fail (error, "FT9368 matcher socket is missing or not private");
  op->socket = g_socket_new (G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM, 0, error);
  if (!op->socket)
    return FALSE;
  g_socket_set_blocking (op->socket, FALSE);
  g_autoptr(GSocketAddress) address = g_unix_socket_address_new (VENDOR_SOCKET);
  g_autoptr(GError) pending = NULL;
  if (!g_socket_connect (op->socket, address, cancel, &pending))
    {
      if (!g_error_matches (pending, G_IO_ERROR, G_IO_ERROR_PENDING))
        {
          g_propagate_error (error, g_steal_pointer (&pending));
          return FALSE;
        }
      if (!g_socket_condition_timed_wait (op->socket, G_IO_OUT, G_USEC_PER_SEC, cancel, error) ||
          !g_socket_check_connect_result (op->socket, error))
        return FALSE;
    }
  g_autoptr(GCredentials) peer = g_socket_get_credentials (op->socket, error);
  if (!peer)
    return FALSE;
  if (g_credentials_get_unix_user (peer, NULL) != 0)
    return fail (error, "FT9368 matcher listener is not system-owned");
  Channel ch = { op->socket, cancel, g_get_monotonic_time () + 5 * G_USEC_PER_SEC };
  return expect (&ch, VENDOR_SYSTEM_READY, error);
}

static gboolean
load_template (Channel *ch, GBytes *data, GError **error)
{
  gsize size;
  gconstpointer bytes = g_bytes_get_data (data, &size);
  guint8 cmd = VENDOR_LOAD_TEMPLATE;
  guint32 length = GUINT32_TO_BE (size);
  return transfer (ch, &cmd, 1, TRUE, error) &&
         transfer (ch, &length, sizeof (length), TRUE, error) &&
         transfer (ch, (void *) bytes, size, TRUE, error) &&
         expect (ch, VENDOR_TEMPLATE_LOADED, error);
}

static gboolean
compare_frame (Channel *ch, Operation *op, guint8 *pixels, GError **error)
{
  gboolean enrolling = op->action == FPI_DEVICE_ACTION_ENROLL;
  guint8 cmd = enrolling ? VENDOR_ENROLL : VENDOR_VERIFY;
  for (guint i = 0; i < (enrolling ? 1 : op->inputs->len); i++)
    {
      guint8 reply[2];
      if ((!enrolling && !load_template (ch, g_ptr_array_index (op->inputs, i), error)) ||
          !transfer (ch, &cmd, 1, TRUE, error) ||
          !transfer (ch, pixels, PIXELS, TRUE, error) ||
          !transfer (ch, reply, sizeof (reply), FALSE, error))
        return FALSE;
      if (reply[0] == VENDOR_CAPTURE_RETRY || (enrolling && reply[0] == VENDOR_UPDATE_RETRY))
        {
          op->match = -1;
          op->retry = fpi_device_retry_new_msg (FP_DEVICE_RETRY_GENERAL, "%s",
                                                reply[0] == VENDOR_UPDATE_RETRY ?
                                                "Use a nearby area of the same finger" :
                                                "Bad capture; lift and try again");
          return TRUE;
        }
      if (reply[1] != VENDOR_HINT_NONE)
        return fail (error, "Malformed FT9368 matcher response");
      if (enrolling)
        {
          if (reply[0] == VENDOR_SAMPLE_ACCEPTED && op->accepted + 1 < VENDOR_MAX_ENROLL_SAMPLES)
            {
              ++op->accepted;
              return TRUE;
            }
          if (reply[0] != VENDOR_ENROLL_COMPLETE)
            return fail (error, "FT9368 matcher did not finalize enrollment");
          guint32 length;
          if (!transfer (ch, &length, sizeof (length), FALSE, error))
            return FALSE;
          length = GUINT32_FROM_BE (length);
          if (length == 0 || length > VENDOR_MAX_TEMPLATE)
            return fail (error, "Invalid FT9368 template length");
          g_autofree guint8 *data = g_malloc0 (length);
          if (!transfer (ch, data, length, FALSE, error))
            {
              explicit_bzero (data, length);
              return FALSE;
            }
          op->output = g_bytes_new_take (g_steal_pointer (&data), length);
          ++op->accepted;
          return TRUE;
        }
      if (reply[0] == VENDOR_MATCH)
        {
          if (op->match >= 0)
            return fail (error, "FT9368 matcher returned multiple matches");
          op->match = i;
        }
      else if (reply[0] != VENDOR_NO_MATCH)
        return fail (error, "FT9368 matcher returned an error");
    }
  return TRUE;
}

static gboolean
capture (Operation *op, GCancellable *cancel, GError **error)
{
  guint8 pixels[PIXELS] = {0};
  gboolean ok = fte4800_read_frame (&op->wire, cancel, pixels, error);
  if (ok && (!memcmp (pixels, pixels + 1, PIXELS - 1) || !memcmp (pixels, op->previous, PIXELS)))
    op->retry = fpi_device_retry_new_msg (FP_DEVICE_RETRY_GENERAL, "Empty or unchanged capture");
  else if (ok)
    {
      memcpy (op->previous, pixels, PIXELS);
      Channel ch = { op->socket, cancel, g_get_monotonic_time () + 5 * G_USEC_PER_SEC };
      ok = compare_frame (&ch, op, pixels, error);
    }
  explicit_bzero (pixels, PIXELS);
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
      case PREPARE:
        ok = connect_worker (op, cancel, &error) && fte4800_qualify (&op->wire, cancel, &error) &&
             fte4800_wait_contact (&op->wire, cancel, FALSE, &error) &&
             fte4800_read_frame (&op->wire, cancel, op->previous, &error);
        break;
      case PRESS: ok = fte4800_wait_contact (&op->wire, cancel, TRUE, &error); break;
      case CAPTURE: ok = capture (op, cancel, &error); break;
      case RELEASE: ok = fte4800_wait_contact (&op->wire, cancel, FALSE, &error); break;
      }
  if (ok && alive (op, cancel, &error))
    g_task_return_boolean (task, TRUE);
  else
    g_task_return_error (task, error ? g_steal_pointer (&error) : fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
}

static void
finish (FpDevice *device, GError *error)
{
  Operation *op = g_steal_pointer (&FPI_DEVICE_FTE4800_T15AA_VENDOR (device)->op);
  g_clear_object (&op->socket);
  explicit_bzero (op->previous, sizeof (op->previous));
  fpi_device_report_finger_status (device, FP_FINGER_STATUS_NONE);
  if (error)
    fpi_device_action_error (device, error);
  else if (op->action == FPI_DEVICE_ACTION_ENROLL)
    {
      FpPrint *print;
      fpi_device_get_enroll_data (device, &print);
      fpi_print_set_type (print, FPI_PRINT_RAW);
      fpi_print_set_device_stored (print, FALSE);
      g_object_set (print, "fpi-data", g_variant_new_from_bytes (G_VARIANT_TYPE ("ay"), op->output, TRUE), NULL);
      fpi_device_enroll_complete (device, g_object_ref (print), NULL);
    }
  else if (op->action == FPI_DEVICE_ACTION_VERIFY)
    {
      fpi_device_verify_report (device, op->retry ? FPI_MATCH_ERROR :
                                op->match == 0 ? FPI_MATCH_SUCCESS : FPI_MATCH_FAIL,
                                NULL, g_steal_pointer (&op->retry));
      fpi_device_verify_complete (device, NULL);
    }
  else
    {
      GPtrArray *gallery;
      fpi_device_get_identify_data (device, &gallery);
      fpi_device_identify_report (device, op->match < 0 ? NULL : g_ptr_array_index (gallery, op->match),
                                  NULL, g_steal_pointer (&op->retry));
      fpi_device_identify_complete (device, NULL);
    }
  g_clear_error (&op->retry);
  g_clear_pointer (&op->output, g_bytes_unref);
  g_clear_pointer (&op->inputs, g_ptr_array_unref);
  g_free (op);
}

static void
step_done (GObject *object, GAsyncResult *res, gpointer data)
{
  FpDevice *device = FP_DEVICE (object);
  Operation *op = FPI_DEVICE_FTE4800_T15AA_VENDOR (device)->op;
  GCancellable *cancel = fpi_device_get_cancellable (device);
  g_autoptr(GError) error = NULL;
  if (!g_task_propagate_boolean (G_TASK (res), &error) || !alive (op, cancel, &error))
    {
      finish (device, g_steal_pointer (&error));
      return;
    }
  switch (op->step)
    {
    case PRESS:
      ++op->touches;
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_PRESENT);
      start_step (device, CAPTURE);
      return;
    case CAPTURE: start_step (device, RELEASE); return;
    case RELEASE:
      if (op->action != FPI_DEVICE_ACTION_ENROLL)
        {
          finish (device, NULL);
          return;
        }
      fpi_device_report_finger_status (device, FP_FINGER_STATUS_NONE);
      if (op->retry)
        fpi_device_enroll_progress (device, op->reported, NULL, g_steal_pointer (&op->retry));
      else if (!op->output && op->accepted > op->reported)
        fpi_device_enroll_progress (device, ++op->reported, NULL, NULL);
      if (!alive (op, cancel, &error))
        finish (device, g_steal_pointer (&error));
      else if (op->output)
        finish (device, NULL);
      else if (op->touches >= MAX_TOUCHES)
        finish (device, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "FT9368 enrollment touch limit reached"));
      else
        break;
      return;
    case PREPARE: break;
    }
  fpi_device_report_finger_status (device, FP_FINGER_STATUS_NEEDED);
  start_step (device, PRESS);
}

static void
start_step (FpDevice *device, Step step)
{
  Operation *op = FPI_DEVICE_FTE4800_T15AA_VENDOR (device)->op;
  op->step = step;
  g_autoptr(GTask) task = g_task_new (device, fpi_device_get_cancellable (device), step_done, NULL);
  g_task_set_task_data (task, op, NULL);
  g_task_run_in_thread (task, step_worker);
}

static gboolean
add_print (FpDevice *device, Operation *op, FpPrint *print)
{
  g_autoptr(GVariant) payload = NULL;
  if (fp_print_compatible (print, device) && fpi_print_get_type (print) == FPI_PRINT_RAW)
    g_object_get (print, "fpi-data", &payload, NULL);
  if (!payload || !g_variant_is_of_type (payload, G_VARIANT_TYPE ("ay")) ||
      !g_variant_get_size (payload) || g_variant_get_size (payload) > VENDOR_MAX_TEMPLATE)
    return FALSE;
  g_ptr_array_add (op->inputs, g_variant_get_data_as_bytes (payload));
  return TRUE;
}

static gboolean
collect_prints (FpDevice *device, Operation *op)
{
  if (op->action == FPI_DEVICE_ACTION_ENROLL)
    return TRUE;
  op->inputs = g_ptr_array_new_with_free_func ((GDestroyNotify) g_bytes_unref);
  if (op->action == FPI_DEVICE_ACTION_VERIFY)
    {
      FpPrint *print;
      fpi_device_get_verify_data (device, &print);
      return add_print (device, op, print);
    }
  GPtrArray *gallery;
  fpi_device_get_identify_data (device, &gallery);
  if (gallery->len > MAX_GALLERY)
    return FALSE;
  for (guint i = 0; i < gallery->len; ++i)
    if (!add_print (device, op, g_ptr_array_index (gallery, i)))
      return FALSE;
  return TRUE;
}

static void
sensor_action (FpDevice *device)
{
  FpiDeviceFte4800T15aaVendor *self = FPI_DEVICE_FTE4800_T15AA_VENDOR (device);
  g_autoptr(GError) error = NULL;
  g_assert (!self->op);
  Operation *op = self->op = g_new0 (Operation, 1);
  op->action = fpi_device_get_current_action (device);
  op->wire.fd = self->fd;
  op->match = -1;
  op->deadline = g_get_monotonic_time () + (op->action == FPI_DEVICE_ACTION_ENROLL ? 120 : 25) * G_USEC_PER_SEC;
  if (!fte4800_read_sleep_offset (&op->wire.sleep_offset, &error))
    finish (device, g_steal_pointer (&error));
  else if (!collect_prints (device, op))
    finish (device, fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID, "Invalid FT9368 vendor template"));
  else
    start_step (device, PREPARE);
}

static void
fpi_device_fte4800_t15aa_vendor_init (FpiDeviceFte4800T15aaVendor *self)
{
  self->fd = -1;
}

static void
fpi_device_fte4800_t15aa_vendor_class_init (FpiDeviceFte4800T15aaVendorClass *klass)
{
  FpDeviceClass *dev = FP_DEVICE_CLASS (klass);
  dev->id = "fte4800_t15aa_vendor";
  dev->full_name = "FocalTech FT9368 (TECNO MEGABOOK T15AA, vendor matcher)";
  dev->type = FP_DEVICE_TYPE_UDEV;
  dev->id_table = ids;
  dev->probe = fte4800_probe;
  dev->scan_type = FP_SCAN_TYPE_PRESS;
  dev->nr_enroll_stages = VENDOR_MAX_ENROLL_SAMPLES;
  dev->open = sensor_open;
  dev->close = sensor_close;
  dev->enroll = sensor_action;
  dev->verify = sensor_action;
  dev->identify = sensor_action;
  fpi_device_class_auto_initialize_features (dev);
}
