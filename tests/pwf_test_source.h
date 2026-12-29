/* SPDX-License-Identifier: MIT */

#ifndef PWF_TEST_SOURCE_H
#define PWF_TEST_SOURCE_H

#include <stdatomic.h>
#include <stdbool.h>

#include <pipewire/pipewire.h>

/* A virtual RGB Video/Source that allocates the way PipeWire's V4L2 source
 * does: DMABUF when the first consumer allows it, a memfd otherwise. The
 * "DMABUF" is a memfd under that label. Consumers link to it by name, so
 * several of them share its one pool of buffers, as with a real camera. */
struct pwf_test_source {
    struct pw_thread_loop* loop;
    struct pw_stream* stream;
    struct spa_hook listener;
    struct spa_source* timer;
    bool unmappable_dmabuf;
    int width;  /* the negotiated frame size, once a consumer has linked */
    int height;
    atomic_int n_buffers; /* buffers allocated, over the source's life */
    atomic_int n_dmabuf;  /* the ones of them labelled DMABUF */
    atomic_int n_frames;  /* frames handed to the graph */
};

/* Sizes the source offers; the first consumer to link picks one. */
#define PWF_TEST_SOURCE_WIDTH 64
#define PWF_TEST_SOURCE_HEIGHT 48
#define PWF_TEST_SOURCE_SMALL_WIDTH 32
#define PWF_TEST_SOURCE_SMALL_HEIGHT 24

struct pwf_test_source_opts {
    bool produce;           /* queue a frame every 33 ms once streaming */
    bool unmappable_dmabuf; /* DMABUF buffers lack SPA_DATA_FLAG_MAPPABLE, as GPU memory can */
};

/* Unique per process, so two test runs at once do not link to each other. */
const char* pwf_test_source_name(void);

/* Brings the source up and waits until consumers can find it. */
void pwf_test_source_start(struct pwf_test_source* src, const struct pwf_test_source_opts* opts);

void pwf_test_source_stop(struct pwf_test_source* src);

/* Waits up to 3 seconds for `value` to reach `want`, then a while longer than
 * the library's report delay, so a late extra shows up too. */
void pwf_test_expect_count(atomic_int* value, int want);

/* Waits up to 3 seconds for `value` to reach at least `min`. */
void pwf_test_expect_at_least(atomic_int* value, int min);

#endif /* PWF_TEST_SOURCE_H */
