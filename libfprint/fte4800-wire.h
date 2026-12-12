// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include "drivers_api.h"

enum { WIDTH = 64, HEIGHT = 80, PIXELS = WIDTH * HEIGHT };
typedef struct {
  int fd;
  gint64 sleep_offset;
} Fte4800Wire;

void fte4800_probe (FpDevice *device);
int fte4800_open (FpDevice *device, GError **error);
gboolean fte4800_read_sleep_offset (gint64 *offset, GError **error);
gboolean fte4800_wire_alive (Fte4800Wire *wire, GCancellable *cancel, GError **error);
gboolean fte4800_qualify (Fte4800Wire *wire, GCancellable *cancel, GError **error);
gboolean fte4800_read_contact (Fte4800Wire *wire, GCancellable *cancel, guint8 *status, GError **error);
gboolean fte4800_wait_contact (Fte4800Wire *wire, GCancellable *cancel, gboolean present, GError **error);
gboolean fte4800_read_frame (Fte4800Wire *wire, GCancellable *cancel, guint8 *frame, GError **error);
