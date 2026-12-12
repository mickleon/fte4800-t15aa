// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef FTE4800_VENDOR_TRIAL_H
#define FTE4800_VENDOR_TRIAL_H

#include "brisk-trial.h"
#include "vendor-protocol.h"

/* wait_for_resume == NULL selects the quick, no-suspend trial. */
int run_vendor_trial(FrameCollector collect, void *transport, const char *launcher,
                     int (*wait_for_resume)(void));

#endif
