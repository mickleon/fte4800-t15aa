// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef FTE4800_BRISK_TRIAL_H
#define FTE4800_BRISK_TRIAL_H

#include <stddef.h>
#include <stdint.h>

// Frame receiver: 1 for a measured sample, 0 for retry on a new contact, -1 to stop.
typedef int (*FrameReceiver)(const uint8_t *pixels, size_t len, void *data);
typedef int (*FrameCollector)(void *transport, unsigned int target,
                              unsigned int limit, unsigned int timeout_sec,
                              FrameReceiver receiver, void *data);

int run_brisk_trial(FrameCollector collect, void *transport);

#endif
