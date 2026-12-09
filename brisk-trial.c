// SPDX-License-Identifier: LGPL-2.1-or-later
// RAM-only comparison harness; never an authentication service.
#include "brisk-trial.h"
#include "fte3600_auth.h"

static const Fte3600AuthIdentity identity = {
    .backend_model = 0x9368,
    .chip_id = 0x9368,
    .width = 64,
    .height = 80,
    .processing_version = FTE3600_AUTH_PROCESSING_VERSION,
};

struct enrollment_trial {
    Fte3600AuthEnrollment *enrollment;
    guint accepted;
    guint rejected;
};

struct comparison_trial {
    const Fte3600AuthTemplate *enrolled;
    const char *label;
    guint compared;
    guint matches;
    guint retries;
};

static gboolean
can_retry(GError *error)
{
    return g_error_matches(error, FTE3600_AUTH_ERROR, FTE3600_AUTH_LOW_QUALITY) ||
           g_error_matches(error, FTE3600_AUTH_ERROR, FTE3600_AUTH_DUPLICATE) ||
           g_error_matches(error, FTE3600_AUTH_ERROR, FTE3600_AUTH_INCONSISTENT);
}

static int
enroll_sample(const uint8_t *pixels, size_t len, void *data)
{
    struct enrollment_trial *trial = data;
    g_autoptr(GError) error = NULL;
    if (fte3600_auth_enrollment_add(trial->enrollment, pixels, len, identity.width,
                                   &trial->accepted, &error)) {
        g_print("BRISK enroll accepted: %u/%u\n", trial->accepted, FTE3600_AUTH_ENROLL_SAMPLES);
        return 1;
    }
    ++trial->rejected;
    g_print("BRISK enroll rejected (%u/%u): %s\n", trial->accepted,
            FTE3600_AUTH_ENROLL_SAMPLES, error ? error->message : "unknown error");
    return can_retry(error) ? 0 : -1;
}

static int
compare_sample(const uint8_t *pixels, size_t len, void *data)
{
    struct comparison_trial *trial = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(Fte3600AuthProbe) probe = fte3600_auth_probe_new(&identity, pixels, len,
                                                            identity.width, &error);
    if (!probe) {
        ++trial->retries;
        g_print("BRISK %s scan rejected: %s\n", trial->label, error ? error->message : "unknown error");
        return can_retry(error) ? 0 : -1;
    }
    Fte3600AuthMatch result;
    if (!fte3600_auth_match(probe, trial->enrolled, &result, &error)) {
        g_printerr("BRISK comparison failed: %s\n", error ? error->message : "unknown error");
        return -1;
    }
    ++trial->compared;
    trial->matches += result.matched;
    g_print("BRISK %s comparison %u: %s (mutual=%u, accepted inliers=%u)\n",
            trial->label, trial->compared, result.matched ? "MATCH" : "NO MATCH",
            result.mutual_matches, result.inliers);
    return 1;
}

int
run_brisk_trial(FrameCollector collect, void *transport)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(Fte3600AuthEnrollment) enrollment = fte3600_auth_enrollment_new(&identity, &error);
    if (!enrollment) {
        g_printerr("BRISK profile unavailable: %s\n", error ? error->message : "unknown error");
        return 2;
    }
    struct enrollment_trial enroll = { .enrollment = enrollment };
    g_print("=== BRISK FT9368 experiment: enrollment in RAM, unchanged upstream policy ===\n");
    g_print("Use one finger. Keep the angle and contact area similar, with a small shift between touches.\n");
    int status = collect(transport, FTE3600_AUTH_ENROLL_SAMPLES, 24, 120, enroll_sample, &enroll);
    if (status) {
        g_print("BRISK enrollment incomplete: %u/%u accepted, %u rejected by matcher; no comparisons.\n",
                enroll.accepted, FTE3600_AUTH_ENROLL_SAMPLES, enroll.rejected);
        return status;
    }
    g_autoptr(Fte3600AuthTemplate) enrolled = fte3600_auth_enrollment_finish(enrollment, &error);
    if (!enrolled) {
        g_printerr("BRISK enrollment did not finish: %s\n", error ? error->message : "unknown error");
        return 2;
    }

    enum { TRIALS = 5 };
    struct comparison_trial same = { .enrolled = enrolled, .label = "same finger" };
    struct comparison_trial other = { .enrolled = enrolled, .label = "different finger" };
    g_print("\n=== BRISK verify: use the enrolled finger ===\n");
    status = collect(transport, TRIALS, 9, 65, compare_sample, &same);
    if (!status || status == 1) {
        g_print("\n=== BRISK verify: switch to a different finger ===\n");
        int other_status = collect(transport, TRIALS, 9, 65, compare_sample, &other);
        if (other_status > status)
            status = other_status;
    }
    g_print("\nBRISK same finger matches: %u/%u; different finger matches: %u/%u; scan retries: %u\n",
            same.matches, same.compared, other.matches, other.compared, same.retries + other.retries);
    g_print("Diagnostic only. This run does not establish biometric security or accuracy.\n");
    if (status)
        return status;
    return same.matches == TRIALS && other.matches == 0 ? 0 : 1;
}
