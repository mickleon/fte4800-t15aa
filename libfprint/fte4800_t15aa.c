// SPDX-License-Identifier: LGPL-2.1-or-later
#define FP_COMPONENT "fte4800_t15aa"
#include "fte4800-wire.h"

#include <string.h>
#include <unistd.h>

typedef enum { QUALIFY, WAIT_ON, TAKE_FRAME, WAIT_OFF } JobType;

typedef struct {
  JobType type;
  Fte4800Wire wire;
  gboolean need_baseline;
  guint8 frame[PIXELS];
} Job;

struct _FpiDeviceFte4800T15aa {
  FpImageDevice parent;
  int fd;
  gint64 sleep_offset;
  GCancellable *in_flight;
  gboolean stopping;
  gboolean have_previous;
  guint8 previous[PIXELS];
};

G_DECLARE_FINAL_TYPE (FpiDeviceFte4800T15aa, fpi_device_fte4800_t15aa,
                      FPI, DEVICE_FTE4800_T15AA, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceFte4800T15aa, fpi_device_fte4800_t15aa, FP_TYPE_IMAGE_DEVICE)

static const FpIdEntry ids[] = {
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_SPIDEV, .spi_acpi_id = "FTE4800" },
  { .udev_types = 0 },
};

static void
sensor_open (FpImageDevice *device)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (device);
  g_autoptr(GError) error = NULL;
  self->fd = fte4800_open (FP_DEVICE (device), &error);
  fpi_image_device_open_complete (device, g_steal_pointer (&error));
}

static void
sensor_close (FpImageDevice *device)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (device);
  close (self->fd);
  self->fd = -1;
  fpi_image_device_close_complete (device, NULL);
}

static void
run_job (GTask *task, gpointer device, gpointer data, GCancellable *cancel)
{
  Job *job = data;
  g_autoptr(GError) error = NULL;
  gboolean ok = FALSE;

  switch (job->type)
    {
    case QUALIFY:
      ok = fte4800_qualify (&job->wire, cancel, &error);
      break;
    case WAIT_ON:
      ok = (!job->need_baseline || (fte4800_wait_contact (&job->wire, cancel, FALSE, &error) &&
                                   fte4800_read_frame (&job->wire, cancel, job->frame, &error))) &&
           fte4800_wait_contact (&job->wire, cancel, TRUE, &error);
      break;
    case TAKE_FRAME:
      ok = fte4800_read_frame (&job->wire, cancel, job->frame, &error);
      break;
    case WAIT_OFF:
      ok = fte4800_wait_contact (&job->wire, cancel, FALSE, &error);
      break;
    }

  if (ok)
    g_task_return_boolean (task, TRUE);
  else
    g_task_return_error (task, g_steal_pointer (&error));
}

static void
clear_previous (FpiDeviceFte4800T15aa *self)
{
  explicit_bzero (self->previous, sizeof (self->previous));
  self->have_previous = FALSE;
}

static void
free_job (Job *job)
{
  explicit_bzero (job->frame, sizeof (job->frame));
  g_free (job);
}

static void
job_complete (GObject *object, GAsyncResult *result, gpointer data)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (object);
  FpImageDevice *device = FP_IMAGE_DEVICE (object);
  GTask *task = G_TASK (result);
  Job *job = g_task_get_task_data (task);
  g_autoptr(GError) error = NULL;

  g_task_propagate_boolean (task, &error);
  g_clear_object (&self->in_flight);
  if (self->stopping)
    {
      self->stopping = FALSE;
      clear_previous (self);
      fpi_image_device_deactivate_complete (device, NULL);
      return;
    }

  if (!error)
    fte4800_wire_alive (&job->wire, fpi_device_get_cancellable (FP_DEVICE (device)), &error);
  if (job->type == QUALIFY)
    {
      fpi_image_device_activate_complete (device, g_steal_pointer (&error));
      return;
    }
  if (error)
    {
      fpi_image_device_session_error (device, g_steal_pointer (&error));
      return;
    }

  switch (job->type)
    {
    case WAIT_ON:
      if (job->need_baseline)
        {
          memcpy (self->previous, job->frame, PIXELS);
          self->have_previous = TRUE;
        }
      fpi_image_device_report_finger_status (device, TRUE);
      break;
    case TAKE_FRAME:
      if (!memcmp (job->frame, job->frame + 1, PIXELS - 1) ||
          (self->have_previous && !memcmp (job->frame, self->previous, PIXELS)))
        {
          fpi_image_device_retry_scan (device, FP_DEVICE_RETRY_GENERAL);
          break;
        }
      memcpy (self->previous, job->frame, PIXELS);
      self->have_previous = TRUE;
      FpImage *image = fp_image_new (WIDTH, HEIGHT);
      memcpy (image->data, job->frame, PIXELS);
      fpi_image_device_image_captured (device, image);
      break;
    case WAIT_OFF:
      fpi_image_device_report_finger_status (device, FALSE);
      break;
    case QUALIFY:
      g_assert_not_reached ();
    }
}

static void
start_job (FpImageDevice *device, JobType type)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (device);
  g_assert (self->in_flight == NULL);
  self->in_flight = g_cancellable_new ();
  Job *job = g_new0 (Job, 1);
  job->type = type;
  job->wire = (Fte4800Wire) { .fd = self->fd, .sleep_offset = self->sleep_offset };
  job->need_baseline = type == WAIT_ON && !self->have_previous;
  g_autoptr(GTask) task = g_task_new (device, self->in_flight, job_complete, NULL);
  g_task_set_task_data (task, job, (GDestroyNotify) free_job);
  /* Never complete before a running SPI ioctl returns; deactivate/close must not race it. */
  g_task_run_in_thread (task, run_job);
}

static void
sensor_activate (FpImageDevice *device)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (device);
  g_autoptr(GError) error = NULL;
  clear_previous (self);
  if (!fte4800_read_sleep_offset (&self->sleep_offset, &error))
    fpi_image_device_activate_complete (device, g_steal_pointer (&error));
  else
    start_job (device, QUALIFY);
}

static void
sensor_deactivate (FpImageDevice *device)
{
  FpiDeviceFte4800T15aa *self = FPI_DEVICE_FTE4800_T15AA (device);
  if (self->in_flight)
    {
      self->stopping = TRUE;
      g_cancellable_cancel (self->in_flight);
      return;
    }
  clear_previous (self);
  fpi_image_device_deactivate_complete (device, NULL);
}

static void
sensor_state (FpImageDevice *device, FpiImageDeviceState state)
{
  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
      start_job (device, WAIT_ON);
      break;
    case FPI_IMAGE_DEVICE_STATE_CAPTURE:
      start_job (device, TAKE_FRAME);
      break;
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
      start_job (device, WAIT_OFF);
      break;
    case FPI_IMAGE_DEVICE_STATE_INACTIVE:
    case FPI_IMAGE_DEVICE_STATE_ACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_IDLE:
    case FPI_IMAGE_DEVICE_STATE_DEACTIVATING:
      break;
    }
}

static void
fpi_device_fte4800_t15aa_init (FpiDeviceFte4800T15aa *self)
{
  self->fd = -1;
}

static void
fpi_device_fte4800_t15aa_class_init (FpiDeviceFte4800T15aaClass *klass)
{
  FpDeviceClass *dev = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image = FP_IMAGE_DEVICE_CLASS (klass);

  dev->id = "fte4800_t15aa";
  dev->full_name = "FocalTech FT9368 (TECNO MEGABOOK T15AA)";
  dev->type = FP_DEVICE_TYPE_UDEV;
  dev->id_table = ids;
  dev->probe = fte4800_probe;
  dev->scan_type = FP_SCAN_TYPE_PRESS;
  /* Use libfprint's default NBIS matcher and threshold, not an easier match rule. */
  image->img_width = WIDTH;
  image->img_height = HEIGHT;
  image->img_open = sensor_open;
  image->img_close = sensor_close;
  image->activate = sensor_activate;
  image->deactivate = sensor_deactivate;
  image->change_state = sensor_state;
}
