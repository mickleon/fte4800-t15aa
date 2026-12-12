// SPDX-License-Identifier: LGPL-2.1-or-later
#define _GNU_SOURCE
#include "vendor-engine.h"
#include "vendor-protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int read_exact(void *dst, size_t size)
{
    uint8_t *p = dst;
    size_t done = 0;
    while (done < size) {
        ssize_t n = read(STDIN_FILENO, p + done, size - done);
        if (n > 0)
            done += (size_t)n;
        else if (n == 0)
            return done ? -1 : 0;
        else if (errno != EINTR)
            return -1;
    }
    return 1;
}

static uint8_t hint;

/* Accept only fixed classifications from diagnostic messages. Never send
 * the text of engine logs (or arbitrary numeric values) out of the sandbox. */
void fte4800_vendor_note(const void *msg, size_t len)
{
    if (!msg)
        return;
    if (len > 2048)
        len = 2048;
    if (memmem(msg, len, "ERRORCODE_ENROLL_OVERLAP", sizeof("ERRORCODE_ENROLL_OVERLAP") - 1))
        hint = VENDOR_HINT_OVERLAP;
    else if (hint == VENDOR_HINT_NONE) {
        if (memmem(msg, len, "too small", sizeof("too small") - 1))
            hint = VENDOR_HINT_AREA;
        else if (memmem(msg, len, "poor quality", sizeof("poor quality") - 1) ||
                 memmem(msg, len, "ERRORCODE_IMAGE_QUALITY", sizeof("ERRORCODE_IMAGE_QUALITY") - 1))
            hint = VENDOR_HINT_QUALITY;
    }
}

static bool send_exact(const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        ssize_t n = send(STDOUT_FILENO, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool reply(uint8_t status)
{
    const uint8_t msg[] = {status, (status == VENDOR_CAPTURE_RETRY || status == VENDOR_UPDATE_RETRY) ?
                                  hint : VENDOR_HINT_NONE};
    return send_exact(msg, sizeof(msg));
}

static void clear_template(uint8_t **tmpl, size_t *len)
{
    if (*tmpl) {
        explicit_bzero(*tmpl, *len);
        free(*tmpl);
    }
    *tmpl = NULL;
    *len = 0;
}

static bool load_template(uint8_t **tmpl, size_t *len)
{
    uint32_t size;
    if (read_exact(&size, sizeof(size)) != 1 || !(size = ntohl(size)) || size > VENDOR_MAX_TEMPLATE)
        return false;
    clear_template(tmpl, len);
    *tmpl = calloc(size, 1);
    if (!*tmpl)
        return false;
    *len = size;
    return read_exact(*tmpl, size) == 1;
}

/* Root-side startup check: open the private socket, never load the DLL here. */
static int probe_system(void)
{
    if (geteuid() != 0)
        return 2;
    alarm(6);
    const struct sockaddr_un address = { .sun_family = AF_UNIX, .sun_path = VENDOR_SOCKET };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct ucred peer;
    socklen_t len = sizeof(peer);
    uint8_t hello[2];
    bool ready = fd >= 0 && connect(fd, (const struct sockaddr *)&address, sizeof(address)) == 0 &&
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 && len == sizeof(peer) && peer.uid == 0 &&
        recv(fd, hello, sizeof(hello), MSG_WAITALL) == sizeof(hello) &&
        hello[0] == VENDOR_SYSTEM_READY && hello[1] == VENDOR_HINT_NONE;
    if (fd >= 0)
        close(fd);
    return ready ? 0 : 2;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--probe-system"))
        return probe_system();
    const struct rlimit no_core = {0, 0};
    const struct rlimit cpu = {30, 30};
    const struct rlimit addr_space = {512 * 1024 * 1024, 512 * 1024 * 1024};
    bool check = argc == 2 && !strcmp(argv[1], "--check");
    bool system = argc == 2 && !strcmp(argv[1], "--system");
    int socket_type = 0;
    socklen_t socket_len = sizeof(socket_type);
    if ((argc != 1 && !check && !system) || getuid() == 0 || geteuid() == 0 ||
        prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) != 1 ||
        access("/proc/self", F_OK) == 0 || access("/etc/passwd", F_OK) == 0 ||
        (system ? access("/run/systemd", F_OK) == 0 : access("/dev", F_OK) == 0) ||
        setrlimit(RLIMIT_CORE, &no_core) || setrlimit(RLIMIT_CPU, &cpu) ||
        setrlimit(RLIMIT_AS, &addr_space) || prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) < 0)
        return 2;
    if (!check && (getsockopt(STDIN_FILENO, SOL_SOCKET, SO_TYPE, &socket_type, &socket_len) < 0 ||
                   socket_type != SOCK_STREAM))
        return 2;

    if (system) {
        struct ucred client;
        socklen_t len = sizeof(client);
        if (getsockopt(STDIN_FILENO, SOL_SOCKET, SO_PEERCRED, &client, &len) < 0 ||
            len != sizeof(client) || client.uid != 0)
            return 2;
    }
    int w = 0, h = 0;
    if (ft_engine_open(system ? VENDOR_DLL : "/app/engine.dll") != 0)
        return 2;
    ft_engine_geometry(&w, &h);
    if (w != VENDOR_WIDTH || h != VENDOR_HEIGHT)
        return 2;
    if (check) {
        puts("FocalTech engine initialized inside the sandbox (64x80). No samples processed.");
        return 0;
    }
    if (!reply(system ? VENDOR_SYSTEM_READY : VENDOR_READY))
        return 2;

    uint8_t frame[VENDOR_PIXELS] = {0};
    uint8_t *tmpl = NULL;
    size_t tmpl_len = 0;
    unsigned int accepted = 0;
    bool enrollment_started = false;
    int result = 2;
    for (;;) {
        uint8_t cmd;
        int n = read_exact(&cmd, 1);
        if (n == 0) {
            result = 0;
            break;
        }
        if (n != 1)
            break;
        if (system && cmd == VENDOR_LOAD_TEMPLATE && !enrollment_started) {
            if (!load_template(&tmpl, &tmpl_len) || !reply(VENDOR_TEMPLATE_LOADED))
                break;
            continue;
        }
        if (cmd != (tmpl ? VENDOR_VERIFY : VENDOR_ENROLL) ||
            read_exact(frame, sizeof(frame)) != 1)
            break;
        if (!tmpl && !enrollment_started) {
            ft_engine_enroll_begin();
            enrollment_started = true;
        }

        uint8_t ack = VENDOR_CAPTURE_RETRY;
        hint = VENDOR_HINT_NONE;
        if (ft_engine_accept(frame, w, h, tmpl ? 1 : 4) == 0) {
            hint = VENDOR_HINT_NONE;
            if (tmpl) {
                int verify = ft_engine_verify(tmpl, tmpl_len);
                ack = verify == 1 ? VENDOR_MATCH : verify == 0 ? VENDOR_NO_MATCH :
                      verify == -2 ? VENDOR_CAPTURE_RETRY : VENDOR_ERROR;
            } else {
                int step = ft_engine_enroll_update();
                if (step == 0 || step == 1) {
                    ++accepted;
                    ack = VENDOR_SAMPLE_ACCEPTED;
                    /* Like the reference FocalTech bridge driver, try commit on
                     * READY or at its 12-sample cap. Only a real, successful
                     * commit permits verification; reaching the cap alone never does. */
                    if (step == 0 || accepted == VENDOR_MAX_ENROLL_SAMPLES)
                        ack = ft_engine_enroll_commit(&tmpl, &tmpl_len) == 0 && tmpl && tmpl_len > 0 &&
                              tmpl_len <= VENDOR_MAX_TEMPLATE ? VENDOR_ENROLL_COMPLETE : VENDOR_COMMIT_REJECTED;
                } else {
                    ack = step == 2 ? VENDOR_UPDATE_RETRY : VENDOR_ERROR;
                }
            }
        }
        explicit_bzero(frame, sizeof(frame));
        if (!reply(ack) || ack == VENDOR_ERROR || ack == VENDOR_COMMIT_REJECTED)
            break;
        if (system && ack == VENDOR_ENROLL_COMPLETE) {
            uint32_t size = htonl(tmpl_len);
            if (!send_exact(&size, sizeof(size)) || !send_exact(tmpl, tmpl_len))
                break;
        }
    }
    explicit_bzero(frame, sizeof(frame));
    clear_template(&tmpl, &tmpl_len);
    ft_engine_close();
    return result;
}
