// SPDX-License-Identifier: GPL-3.0-only
#include "bridge.h"
#include <stdatomic.h>
#include <pthread.h>

// Single producer. A timed-out packet stays owned by the consumer until it
// explicitly releases it. A mode switch invalidates all previous output IDs.
static atomic_uint output, game_pid;
static atomic_int ready;
#ifdef G6_EMBEDDED
static const g6_picture *current;
static pthread_t worker;
static int started;
#else
static g6_picture packet;
#endif
static unsigned epoch;
static uint64_t result;
void g6_set_output(unsigned id, pid_t pid) {
    atomic_store(&game_pid, pid);
    atomic_store(&output, id);
}
unsigned g6_output(void) { return atomic_load(&output); }
const g6_picture *g6_take(unsigned *id) {
    if (atomic_load(&ready) != 1) return NULL;
    *id = epoch;
#ifdef G6_EMBEDDED
    return current;
#else
    return &packet;
#endif
}
void g6_finish(uint64_t shown_us) {
    result = shown_us;
    atomic_store(&ready, 2);
}
#ifdef G6_EMBEDDED
// Producer keeps its buffer immutable through completion. It can continue to
// service audio/radio and check the stop file while the deadline approaches.
void g6_offer(const g6_picture *pic, unsigned id) {
    current = pic;
    epoch = id;
    atomic_store(&ready, 1);
}
int g6_collect(uint64_t *shown) {
    if (atomic_load(&ready) != 2) return 0;
    *shown = result;
    atomic_store(&ready, 0);
    return 1;
}
int g6_start(void) {
    if (started) return 1;
    // Initialize the SDK audio device on the LPZ control thread before any
    // report thread starts. No renderer or network callback opens the device.
    if (!g6_report_init()) return 0;
    if (pthread_create(&worker, NULL, g6_report_thread, NULL)) {
        g6_report_close();
        return 0;
    }
    started = 1;
    return 1;
}
void g6_shutdown(void) {
    if (!started) return;
    g6_set_output(0, 0);
    g6_request_stop();
    pthread_join(worker, NULL);
    started = 0;
}
#else
static int post(unsigned id, uint64_t *shown) {
    epoch = id;
    atomic_store(&ready, 1);
    for (int i = 0; i < 700; ++i) {
        if (atomic_load(&ready) == 2) {
            *shown = result;
            atomic_store(&ready, 0);
            return 0;
        }
        usleep(1000);
    }
    return -1;
}
static void *receiver(void *arg) {
    (void)arg;
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = g6_local();
    if (l < 0) return NULL;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 1)) { close(l); return NULL; }
    for (;;) {
        int fd = accept(l, NULL, NULL);
        if (fd < 0) { usleep(100000); continue; }
        unsigned id = g6_output();
        g6_hello_local h = {G6_LOCAL_MAGIC, atomic_load(&game_pid), id};
        if (!id || g6_limits(fd) || g6_io(fd, &h, sizeof h, 1)) { close(fd); continue; }
        uint32_t op;
        while (id == g6_output() && !g6_io(fd, &op, sizeof op, 0)) {
            uint64_t shown = 0;
            if (id != g6_output() || op > 1) break;
            if (op && (atomic_load(&ready) == 1 || g6_body(fd, &packet, id & 2, 0) || post(id, &shown))) break;
            if (g6_io(fd, &shown, sizeof shown, 1)) break;
        }
        close(fd);
        // Lost producer, including a report restart. Clear on the same output only.
        while (atomic_load(&ready) == 1 && id == g6_output()) usleep(10000);
        if (id == g6_output()) {
            uint64_t ignored;
            packet.h = (g6_header){0};
            post(id, &ignored);
        }
    }
}
int g6_start(void) {
    static int started;
    if (started) return 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, receiver, NULL)) return 0;
    pthread_detach(thread);
    return started = 1;
}
#endif
