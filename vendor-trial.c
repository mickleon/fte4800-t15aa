// SPDX-License-Identifier: LGPL-2.1-or-later
#define _GNU_SOURCE
#include "vendor-trial.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct trial {
    int fd;
    bool enrolled;
    unsigned int accepts;
    unsigned int capture_rejected;
    unsigned int update_rejected;
    unsigned int compared;
    unsigned int matches;
};

static bool parse_id(const char *value, unsigned long *id)
{
    if (!value || !*value || value[strspn(value, "0123456789")])
        return false;
    errno = 0;
    *id = strtoul(value, NULL, 10);
    return !errno && *id > 0 && *id < UINT32_MAX;
}

static void launch(const char *launcher, int channel, uid_t uid, gid_t gid)
{
    int nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (nullfd < 0 || dup2(channel, STDIN_FILENO) < 0 || dup2(channel, STDOUT_FILENO) < 0 ||
        dup2(nullfd, STDERR_FILENO) < 0 || close_range(3, UINT_MAX, 0) < 0)
        _exit(126);
    if (geteuid() == 0 && (setgroups(0, NULL) || setresgid(gid, gid, gid) || setresuid(uid, uid, uid)))
        _exit(126);
    if (getuid() == 0 || geteuid() == 0 || getuid() != geteuid() ||
        prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) < 0 ||
        prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) < 0)
        _exit(126);

    char *const args[] = {"bash", (char *)launcher, "--vendor-sandbox", NULL};
    char *const environment[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", NULL};
    execve("/usr/bin/bash", args, environment);
    _exit(126);
}

static int64_t monotonic_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) < 0)
        return -1;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static bool exchange_bytes(int fd, uint8_t *buf, size_t len, bool sending)
{
    int64_t start = monotonic_ms();
    if (start < 0)
        return false;
    int64_t deadline = start + 5000;
    while (len) {
        int64_t now = monotonic_ms();
        if (now < 0 || now >= deadline)
            return false;
        struct pollfd pfd = { .fd = fd, .events = sending ? POLLOUT : POLLIN };
        int ready = poll(&pfd, 1, (int)(deadline - now));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0 || !(pfd.revents & pfd.events))
            return false;
        ssize_t n = sending ? send(fd, buf, len, MSG_DONTWAIT | MSG_NOSIGNAL) :
                              recv(fd, buf, len, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (n <= 0)
            return false;
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

static int send_sample(const uint8_t *pixels, size_t len, void *data)
{
    struct trial *trial = data;
    uint8_t request[1 + VENDOR_PIXELS];
    if (len != VENDOR_PIXELS)
        return -1;
    request[0] = trial->enrolled ? VENDOR_VERIFY : VENDOR_ENROLL;
    memcpy(request + 1, pixels, len);
    bool sent = exchange_bytes(trial->fd, request, sizeof(request), true);
    explicit_bzero(request, sizeof(request));
    uint8_t reply[2];
    if (!sent || !exchange_bytes(trial->fd, reply, sizeof(reply), false)) {
        fputs("The isolated matcher stopped or did not reply in time.\n", stderr);
        return -1;
    }
    uint8_t ack = reply[0], hint = reply[1];
    if (ack == VENDOR_CAPTURE_RETRY || (!trial->enrolled && ack == VENDOR_UPDATE_RETRY)) {
        if (ack == VENDOR_CAPTURE_RETRY) {
            ++trial->capture_rejected;
            fputs("Vendor rejected the capture: ", stdout);
        } else {
            ++trial->update_rejected;
            fputs("Vendor did not add it to the template: ", stdout);
        }
        switch (hint) {
        case VENDOR_HINT_QUALITY:
            puts("poor image quality; dry the pad and use even pressure.");
            break;
        case VENDOR_HINT_AREA:
            puts("too little contact area; place the pad flatter, not just the tip.");
            break;
        case VENDOR_HINT_OVERLAP:
            puts("area-overlap check; make a small shift while keeping part of the previous area.");
            break;
        default:
            puts(ack == VENDOR_UPDATE_RETRY ?
                 "try a nearby area of the same pad, without sliding." :
                 "try flat, steady contact with the dry pad.");
            break;
        }
        return 0;
    }
    if (!trial->enrolled && (ack == VENDOR_SAMPLE_ACCEPTED || ack == VENDOR_ENROLL_COMPLETE)) {
        ++trial->accepts;
        trial->enrolled = ack == VENDOR_ENROLL_COMPLETE;
        printf("Vendor enrollment: %u accepted%s.\n", trial->accepts,
               trial->enrolled ? ", template ready" : "");
        if (!trial->enrolled)
            puts("For the next touch, try a small shift around the center of the same finger pad.");
        return trial->enrolled ? 2 : 1;
    }
    if (trial->enrolled && (ack == VENDOR_MATCH || ack == VENDOR_NO_MATCH)) {
        ++trial->compared;
        trial->matches += ack == VENDOR_MATCH;
        printf("Vendor comparison %u: %s\n", trial->compared, ack == VENDOR_MATCH ? "MATCH" : "NO MATCH");
        return 1;
    }
    if (!trial->enrolled && ack == VENDOR_COMMIT_REJECTED) {
        ++trial->accepts;
        fprintf(stderr, "The DLL refused to finalize the template after %u accepted samples.\n", trial->accepts);
    } else {
        fputs("The isolated matcher could not complete the request.\n", stderr);
    }
    return -1;
}

struct verification_group {
    const char *instruction;
    unsigned int goal;
    unsigned int matches;
    unsigned int compared;
    unsigned int rejected;
};

static int compare_group(FrameCollector collect, void *transport, struct trial *trial,
                         struct verification_group *group)
{
    printf("\n=== %s ===\n", group->instruction);
    trial->matches = trial->compared = trial->capture_rejected = 0;
    int status = collect(transport, group->goal, 2 * group->goal, group->goal > 4 ? 100 : 65,
                         send_sample, trial);
    group->matches = trial->matches;
    group->compared = trial->compared;
    group->rejected = trial->capture_rejected;
    return status;
}

static int compare_round(FrameCollector collect, void *transport, struct trial *trial, const char *phase)
{
    struct verification_group same = { .instruction = "Use the enrolled finger", .goal = phase ? 8 : 4 };
    struct verification_group other_a = { .instruction = phase ?
        "Switch to non-enrolled finger A (e.g. the middle finger)" : "Switch to a different finger", .goal = 4 };
    struct verification_group other_b = { .instruction =
        "Switch to non-enrolled finger B (e.g. the ring finger), different from A", .goal = 4 };
    struct verification_group *groups[] = { &same, &other_a, &other_b };
    int status = 0;
    for (size_t i = 0; i < (phase ? 3u : 2u); ++i) {
        int result = compare_group(collect, transport, trial, groups[i]);
        if (result > status)
            status = result;
        if (result == 2)
            break;
    }
    if (phase) {
        printf("\nVendor %s: same finger %u/%u; other A %u/%u; other B %u/%u; "
               "rejected scans (same/A/B): %u/%u/%u.\n", phase, same.matches, same.compared,
               other_a.matches, other_a.compared, other_b.matches, other_b.compared,
               same.rejected, other_a.rejected, other_b.rejected);
    } else {
        printf("\nVendor same finger: %u/%u; different finger: %u/%u; rejected scans: %u.\n",
               same.matches, same.compared, other_a.matches, other_a.compared, same.rejected + other_a.rejected);
    }
    if (status)
        return status;
    return same.matches == same.goal && other_a.compared == other_a.goal && !other_a.matches &&
           (!phase || (other_b.compared == other_b.goal && !other_b.matches)) ? 0 : 1;
}

static int run(FrameCollector collect, void *transport, struct trial *trial, int (*wait_for_resume)(void))
{
    uint8_t hello[2];
    if (!exchange_bytes(trial->fd, hello, sizeof(hello), false) ||
        hello[0] != VENDOR_READY || hello[1] != VENDOR_HINT_NONE) {
        fputs("The worker did not start. Run bash install.sh --vendor-sandbox --check without sudo.\n", stderr);
        return 2;
    }
    puts("FocalTech trial: use one dry finger, starting at the center of its pad. Lift between touches.");
    int status = collect(transport, VENDOR_MAX_ENROLL_SAMPLES, 28, 120, send_sample, trial);
    printf("Vendor enrollment %s: %u accepted, %u capture rejects, %u template-update rejects.\n",
           trial->enrolled && !status ? "complete" : "incomplete",
           trial->accepts, trial->capture_rejected, trial->update_rejected);
    if (!trial->enrolled || status)
        return status ? status : 1;

    if (!wait_for_resume)
        return compare_round(collect, transport, trial, NULL);

    puts("\n=== Before suspend ===");
    status = compare_round(collect, transport, trial, "before suspend");
    if (status == 2)
        return status;
    puts("Keep this terminal open. The enrolled template stays in the running sandbox.");
    int resume_status = wait_for_resume();
    if (resume_status)
        return resume_status;
    puts("\n=== After resume: same template, use the same three fingers in the same order ===");
    int after_status = compare_round(collect, transport, trial, "after resume");
    return after_status > status ? after_status : status;
}

int run_vendor_trial(FrameCollector collect, void *transport, const char *launcher,
                     int (*wait_for_resume)(void))
{
    unsigned long uid = getuid(), gid = getgid();
    if (launcher[0] != '/' || (geteuid() == 0 &&
        (!parse_id(getenv("SUDO_UID"), &uid) || !parse_id(getenv("SUDO_GID"), &gid)))) {
        fputs("Use sudo from your regular user account and an absolute sandbox launcher path.\n", stderr);
        return 2;
    }
    int channels[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channels) < 0) {
        perror("Worker socket");
        return 2;
    }
    pid_t child = fork();
    if (child < 0) {
        perror("Starting worker");
        close(channels[0]);
        close(channels[1]);
        return 2;
    }
    if (!child) {
        close(channels[0]);
        launch(launcher, channels[1], (uid_t)uid, (gid_t)gid);
    }
    close(channels[1]);
    struct trial trial = { .fd = channels[0] };
    int status = run(collect, transport, &trial, wait_for_resume);
    close(trial.fd);
    for (unsigned int i = 0; i < 25; ++i) {
        pid_t exited = waitpid(child, NULL, WNOHANG);
        if (exited == child || (exited < 0 && errno == ECHILD))
            return status;
        usleep(10000);
    }
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
        ;
    return status;
}
