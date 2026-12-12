// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "fte4800-brisk-upstream/libfprint/drivers/fte3600/include/fte3600_auth.h"

enum { FTE4800_MAX_SEEDS = 4 };
typedef enum {
  FTE4800_SEED_WAITING,
  FTE4800_SEED_PAIRED,
  FTE4800_SEED_REJECTED,
} Fte4800SeedResult;

/* seeds owns one-sample candidates, never accepted enrollment stages.
 * Use the upstream strict enrollment check for every candidate pair; do
 * not merge unpaired samples or retain them in the committed template. */
static inline Fte4800SeedResult
fte4800_seed_add (GPtrArray *seeds, const Fte3600AuthIdentity *identity,
                  const guint8 *pixels, gsize length, gsize stride,
                  Fte3600AuthCancelFunc cancel, gpointer cancel_data,
                  Fte3600AuthEnrollment **paired, GError **error)
{
  *paired = NULL;
  for (guint i = seeds->len; i > 0; i--)
    {
      g_autoptr(GError) local_error = NULL;
      Fte3600AuthEnrollment *seed = g_ptr_array_index (seeds, i - 1);
      if (fte3600_auth_enrollment_add_full (seed, pixels, length, stride, NULL,
                                            cancel, cancel_data, &local_error))
        {
          *paired = g_ptr_array_steal_index (seeds, i - 1);
          g_ptr_array_set_size (seeds, 0);
          return FTE4800_SEED_PAIRED;
        }
      if (!g_error_matches (local_error, FTE3600_AUTH_ERROR, FTE3600_AUTH_INCONSISTENT))
        {
          g_propagate_error (error, g_steal_pointer (&local_error));
          return FTE4800_SEED_REJECTED;
        }
    }

  g_autoptr(Fte3600AuthEnrollment) seed = fte3600_auth_enrollment_new (identity, error);
  if (!seed || !fte3600_auth_enrollment_add_full (seed, pixels, length, stride, NULL,
                                                   cancel, cancel_data, error))
    return FTE4800_SEED_REJECTED;
  if (seeds->len == FTE4800_MAX_SEEDS)
    g_ptr_array_remove_index (seeds, 0);
  g_ptr_array_add (seeds, g_steal_pointer (&seed));
  return FTE4800_SEED_WAITING;
}
