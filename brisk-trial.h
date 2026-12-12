// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef FTE4800_BRISK_TRIAL_H
#define FTE4800_BRISK_TRIAL_H

#include <stddef.h>
#include <stdint.h>

// Receiver: 0 means retry, 1 counts a sample, 2 counts a final sample,
// and a negative value aborts the collection.
typedef int (*FrameReceiver)(const uint8_t *pixels, size_t len, void *data);
typedef int (*FrameCollector)(void *transport, unsigned int target,
                              unsigned int limit, unsigned int timeout_sec,
                              FrameReceiver receiver, void *data);

int run_brisk_trial(FrameCollector collect, void *transport);

#endif
