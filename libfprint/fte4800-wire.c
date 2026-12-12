// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fte4800-wire.h"
#include "touch-gate.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define SENSOR_SYSFS "/sys/bus/spi/devices/spi-FTE4800:00"

enum { SPI_HZ = 1000000 };

static gboolean
matches_text (const char *path, const char *expected)
{
  g_autofree char *text = NULL;
  return g_file_get_contents (path, &text, NULL, NULL) &&
         g_str_equal (g_strstrip (text), expected);
}

static gboolean
is_t15aa (void)
{
  return matches_text ("/sys/class/dmi/id/sys_vendor", "TECNO Mobile Limited") &&
         matches_text ("/sys/class/dmi/id/product_name", "MEGABOOK T15AA") &&
         matches_text (SENSOR_SYSFS "/firmware_node/path", "\\_SB_.PC00.SPI1.FPNT");
}

void
fte4800_probe (FpDevice *device)
{
  fpi_device_probe_complete (device, "acpi-FTE4800-00", NULL,
                             is_t15aa () ? NULL :
                             fpi_device_error_new (FP_DEVICE_ERROR_NOT_SUPPORTED));
}

static gboolean
set_errno_error (GError **error, const char *where, int saved_errno)
{
  g_set_error (error, G_IO_ERROR, g_io_error_from_errno (saved_errno),
               "%s: %s", where, g_strerror (saved_errno));
  return FALSE;
}

static gboolean
is_sensor_fd (int fd)
{
  struct stat st;
  if (fstat (fd, &st) < 0 || !S_ISCHR (st.st_mode))
    return FALSE;

  g_autofree char *path = g_strdup_printf ("/sys/dev/char/%u:%u/device",
                                          major (st.st_rdev), minor (st.st_rdev));
  g_autofree char *actual = realpath (path, NULL);
  g_autofree char *expected = realpath (SENSOR_SYSFS, NULL);
  return actual && expected && g_str_equal (actual, expected);
}

int
fte4800_open (FpDevice *device, GError **out_error)
{
  int fd = -1;
  const char *node = fpi_device_get_udev_data (FP_DEVICE (device), FPI_DEVICE_UDEV_SUBTYPE_SPIDEV);
  g_autoptr(GError) error = NULL;
  guint32 mode, speed;
  guint8 bits;

  if (!node || !is_t15aa ())
    error = fpi_device_error_new (FP_DEVICE_ERROR_NOT_SUPPORTED);
  else if ((fd = open (node, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)) < 0)
    set_errno_error (&error, "Opening spidev", errno);
  else if (!is_sensor_fd (fd))
    error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "Wrong SPI character device");
  else if (ioctl (fd, SPI_IOC_RD_MODE32, &mode) < 0 ||
           ioctl (fd, SPI_IOC_RD_BITS_PER_WORD, &bits) < 0 ||
           ioctl (fd, SPI_IOC_RD_MAX_SPEED_HZ, &speed) < 0)
    set_errno_error (&error, "Reading SPI settings", errno);
  else if (mode != SPI_MODE_0 || (bits != 8 && bits != 0) || speed < SPI_HZ)
    error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "Unexpected SPI settings");

  if (error && fd >= 0)
    {
      close (fd);
      fd = -1;
    }
  if (error)
    g_propagate_error (out_error, g_steal_pointer (&error));
  return fd;
}

gboolean
fte4800_read_sleep_offset (gint64 *offset, GError **error)
{
  for (guint i = 0; i < 5; i++)
    {
      struct timespec boot;
      gint64 before = g_get_monotonic_time ();
      if (clock_gettime (CLOCK_BOOTTIME, &boot) < 0)
        return set_errno_error (error, "Reading sleep clock", errno);
      gint64 after = g_get_monotonic_time ();
      if (after - before <= 20 * 1000)
        {
          *offset = (gint64) boot.tv_sec * G_USEC_PER_SEC + boot.tv_nsec / 1000 -
                    before - (after - before) / 2;
          return TRUE;
        }
    }
  *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Cannot sample system sleep clock");
  return FALSE;
}

gboolean
fte4800_wire_alive (Fte4800Wire *wire, GCancellable *cancel, GError **error)
{
  gint64 offset;
  if (g_cancellable_set_error_if_cancelled (cancel, error) ||
      !fte4800_read_sleep_offset (&offset, error))
    return FALSE;
  if (offset - wire->sleep_offset >= 100 * 1000)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                        "FT9368 session interrupted by system sleep; retry");
      return FALSE;
    }
  return TRUE;
}

static gboolean
wire_pause (Fte4800Wire *wire, GCancellable *cancel, guint delay_ms, GError **error)
{
  while (delay_ms)
    {
      guint slice = MIN (delay_ms, 10);
      if (!fte4800_wire_alive (wire, cancel, error))
        return FALSE;
      g_usleep (slice * 1000);
      delay_ms -= slice;
    }
  return fte4800_wire_alive (wire, cancel, error);
}

static gboolean
spi_message (Fte4800Wire *wire, GCancellable *cancel, struct spi_ioc_transfer *xf,
             unsigned long cmd, int length, GError **error)
{
  if (!fte4800_wire_alive (wire, cancel, error))
    return FALSE;
  int ret = ioctl (wire->fd, cmd, xf);
  if (ret < 0)
    return set_errno_error (error, "FT9368 transfer", errno);
  if (ret != length)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "Incomplete FT9368 transfer");
      return FALSE;
    }
  return fte4800_wire_alive (wire, cancel, error);
}

static gboolean
spi_write (Fte4800Wire *wire, GCancellable *cancel, const guint8 *bytes, guint len, GError **error)
{
  struct spi_ioc_transfer xf = {
    .tx_buf = (uintptr_t) bytes, .len = len, .speed_hz = SPI_HZ, .bits_per_word = 8,
  };
  return spi_message (wire, cancel, &xf, SPI_IOC_MESSAGE (1), len, error);
}

static gboolean
spi_read_reg (Fte4800Wire *wire, GCancellable *cancel, guint16 addr, guint8 *out, guint16 len,
              GError **error)
{
  guint8 header[] = { addr >> 8, addr & 0xff, len >> 8, len & 0xff, 0, 0, 0 };
  struct spi_ioc_transfer xf[] = {
    { .tx_buf = (uintptr_t) header, .len = sizeof (header), .speed_hz = SPI_HZ, .bits_per_word = 8 },
    { .rx_buf = (uintptr_t) out, .len = len, .speed_hz = SPI_HZ, .bits_per_word = 8 },
  };
  return spi_message (wire, cancel, xf, SPI_IOC_MESSAGE (2), sizeof (header) + len, error);
}

static gboolean
wake (Fte4800Wire *wire, GCancellable *cancel, GError **error)
{
  static const guint8 cmd[] = { 0xff, 0, 0, 0 };
  return spi_write (wire, cancel, cmd, sizeof (cmd), error) &&
         wire_pause (wire, cancel, 5, error);
}

gboolean
fte4800_qualify (Fte4800Wire *wire, GCancellable *cancel, GError **error)
{
  guint streak = 0;
  for (guint i = 0; i < 4; i++)
    {
      guint8 info[32];
      if (!wake (wire, cancel, error) ||
          !spi_read_reg (wire, cancel, 0x9180, info, sizeof (info), error))
        return FALSE;
      if (info[19] == 0x93 && info[20] == 0x68 && info[22] == 0xaa &&
          info[23] == WIDTH && info[24] == HEIGHT)
        {
          if (++streak == 2)
            return TRUE;
        }
      else
        streak = 0;
      if (!wire_pause (wire, cancel, 150, error))
        return FALSE;
    }
  *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "FT9368 did not identify reliably");
  return FALSE;
}

gboolean
fte4800_read_contact (Fte4800Wire *wire, GCancellable *cancel, guint8 *status, GError **error)
{
  guint8 info[6];
  if (!wake (wire, cancel, error) ||
      !spi_read_reg (wire, cancel, 0x9180, info, sizeof (info), error))
    return FALSE;
  *status = info[1];
  return TRUE;
}

gboolean
fte4800_wait_contact (Fte4800Wire *wire, GCancellable *cancel, gboolean present, GError **error)
{
  struct touch_gate gate = { .state = present ? WAIT_PRESS : WAIT_RELEASE };
  gint64 until = g_get_monotonic_time () + 25 * G_USEC_PER_SEC;
  guint bad = 0;
  while (g_get_monotonic_time () < until)
    {
      guint8 status;
      if (!fte4800_read_contact (wire, cancel, &status, error))
        return FALSE;
      if (status == 0 || status == 0x11)
        bad = 0;
      else if (++bad == 8)
        break;
      if (touch_update (&gate, status) != NO_EDGE)
        return TRUE;
      if (!wire_pause (wire, cancel, 50, error))
        return FALSE;
    }
  *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                    bad == 8 ? "FT9368 touch status unavailable" :
                                    present ? "Timed out waiting for touch" : "Timed out waiting for release");
  return FALSE;
}

gboolean
fte4800_read_frame (Fte4800Wire *wire, GCancellable *cancel, guint8 *frame, GError **error)
{
  static const guint8 trigger[] = { 0x70, 0x07, 0xf8, 0, 0x3b, 0, 0, 0, 1, 0, 0 };
  return wake (wire, cancel, error) &&
         spi_write (wire, cancel, trigger, sizeof (trigger), error) &&
         wire_pause (wire, cancel, 60, error) &&
         spi_read_reg (wire, cancel, 0x9080, frame, PIXELS, error);
}
