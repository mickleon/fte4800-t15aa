// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fte4800-enroll-seed.h"
#include "fte4800-brisk-upstream/libfprint/drivers/fte3600/auth_test_image.h"

#define W 64
#define H 80

static const Fte3600AuthIdentity identity = {
  .backend_model = 0x9368, .chip_id = 0x9368, .width = W, .height = H,
  .processing_version = FTE3600_AUTH_PROCESSING_VERSION,
};

static void
nonconsecutive_pair (void)
{
  g_autoptr(GPtrArray) seeds = g_ptr_array_new_with_free_func ((GDestroyNotify) fte3600_auth_enrollment_free);
  g_autoptr(Fte3600AuthEnrollment) enrollment = NULL;
  g_autoptr(GError) error = NULL;
  guint8 pixels[W * H];

  fte3600_auth_test_image (pixels, W, H, FTE3600_AUTH_TEST_SEED, 0);
  g_assert_cmpint (fte4800_seed_add (seeds, &identity, pixels, sizeof (pixels), W,
                                    NULL, NULL, &enrollment, &error), ==, FTE4800_SEED_WAITING);
  g_assert_no_error (error);
  g_assert_null (enrollment);
  g_assert_cmpuint (seeds->len, ==, 1);

  /* An identical frame is not a second independent enrollment sample. */
  g_assert_cmpint (fte4800_seed_add (seeds, &identity, pixels, sizeof (pixels), W,
                                    NULL, NULL, &enrollment, &error), ==, FTE4800_SEED_REJECTED);
  g_assert_error (error, FTE3600_AUTH_ERROR, FTE3600_AUTH_DUPLICATE);
  g_clear_error (&error);
  g_assert_cmpuint (seeds->len, ==, 1);

  /* An unrelated frame can become a candidate, but not an accepted stage. */
  fte3600_auth_test_image (pixels, W, H, FTE3600_AUTH_TEST_OTHER_SEED, 0);
  g_assert_cmpint (fte4800_seed_add (seeds, &identity, pixels, sizeof (pixels), W,
                                    NULL, NULL, &enrollment, &error), ==, FTE4800_SEED_WAITING);
  g_assert_no_error (error);
  g_assert_null (enrollment);
  g_assert_cmpuint (seeds->len, ==, 2);

  fte3600_auth_test_image (pixels, W, H, FTE3600_AUTH_TEST_SEED, 1);
  g_assert_cmpint (fte4800_seed_add (seeds, &identity, pixels, sizeof (pixels), W,
                                    NULL, NULL, &enrollment, &error), ==, FTE4800_SEED_PAIRED);
  g_assert_no_error (error);
  g_assert_cmpuint (seeds->len, ==, 0);
  g_assert_cmpuint (fte3600_auth_enrollment_count (enrollment), ==, 2);

  /* After the pair, unrelated samples are still rejected by the matcher. */
  fte3600_auth_test_image (pixels, W, H, FTE3600_AUTH_TEST_OTHER_SEED, 1);
  g_assert_false (fte3600_auth_enrollment_add (enrollment, pixels, sizeof (pixels), W, NULL, &error));
  g_assert_error (error, FTE3600_AUTH_ERROR, FTE3600_AUTH_INCONSISTENT);
  g_clear_error (&error);
  g_assert_cmpuint (fte3600_auth_enrollment_count (enrollment), ==, 2);

  g_assert_null (fte3600_auth_enrollment_finish (enrollment, &error));
  g_assert_error (error, FTE3600_AUTH_ERROR, FTE3600_AUTH_INCOMPLETE);
  g_clear_error (&error);
  for (guint i = 2; i < FTE3600_AUTH_ENROLL_SAMPLES; i++)
    {
      fte3600_auth_test_image (pixels, W, H, FTE3600_AUTH_TEST_SEED, i);
      g_assert_true (fte3600_auth_enrollment_add (enrollment, pixels, sizeof (pixels), W, NULL, &error));
      g_assert_no_error (error);
    }
  g_autoptr(Fte3600AuthTemplate) tmpl = fte3600_auth_enrollment_finish (enrollment, &error);
  g_assert_no_error (error);
  g_assert_nonnull (tmpl);

  for (guint i = 0; i < 2; i++)
    {
      fte3600_auth_test_image (pixels, W, H, i ? FTE3600_AUTH_TEST_OTHER_SEED : FTE3600_AUTH_TEST_SEED, 8);
      g_autoptr(Fte3600AuthProbe) probe = fte3600_auth_probe_new (&identity, pixels, sizeof (pixels), W, &error);
      g_assert_no_error (error);
      Fte3600AuthMatch result;
      g_assert_true (fte3600_auth_match (probe, tmpl, &result, &error));
      g_assert_no_error (error);
      g_assert_cmpint (result.matched, ==, i == 0);
    }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/fte4800/enrollment/nonconsecutive-pair", nonconsecutive_pair);
  return g_test_run ();
}
