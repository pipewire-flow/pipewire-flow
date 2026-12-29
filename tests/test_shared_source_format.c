/* SPDX-License-Identifier: MIT */

/* Consumers that join a source another consumer already configured. PipeWire
 * hands a late consumer the format and buffers the first one settled, even
 * when they are not what the late one asked for, so the library has to notice
 * and say so rather than deliver frames the application cannot read. */

#include <stdatomic.h>
#include <unistd.h>

#include "pwf/pwf_filter.h"
#include "pwf/pwf_stream.h"
#include "pwf_test.h"
#include "pwf_test_source.h"

struct consumer {
    size_t want_size;      /* bytes a frame of the requested format holds */
    atomic_int frames;     /* deliveries that carried a frame */
    atomic_int wrong_size; /* of them, the ones not of the requested size */
    atomic_int errors;
    atomic_int last_error;
};

static void consumer_init(struct consumer* c, int width, int height)
{
    c->want_size = (size_t)width * 3 * (size_t)height;
    atomic_init(&c->frames, 0);
    atomic_init(&c->wrong_size, 0);
    atomic_init(&c->errors, 0);
    atomic_init(&c->last_error, PWF_OK);
}

static void note_frame(struct consumer* c, const void* data, size_t size, bool dmabuf)
{
    if (!dmabuf && !data)
        return;
    atomic_fetch_add(&c->frames, 1);
    if (!dmabuf && size != c->want_size)
        atomic_fetch_add(&c->wrong_size, 1);
}

static void note_error(struct consumer* c, enum pwf_error error_code)
{
    atomic_store(&c->last_error, error_code);
    atomic_fetch_add(&c->errors, 1);
}

static void on_cpu_data(struct pwf_stream* stream, const struct pwf_stream_buffer* buf, void* user_data)
{
    (void)stream;
    note_frame(user_data, buf->data, buf->size, false);
}

static void on_dmabuf_data(struct pwf_stream* stream, const struct pwf_stream_buffer* buf, void* user_data)
{
    (void)stream;
    note_frame(user_data, buf->data, buf->size, true);
}

static void on_stream_error(struct pwf_stream* stream, enum pwf_error error_code, void* user_data)
{
    (void)stream;
    note_error(user_data, error_code);
}

static void on_filter(struct pwf_filter* filter, struct pwf_filter_port_buffer* buffers, size_t n_buffers,
                      void* user_data)
{
    (void)filter;
    for (size_t i = 0; i < n_buffers; i++)
        note_frame(user_data, buffers[i].data, buffers[i].size, false);
}

static void on_filter_error(struct pwf_filter* filter, struct pwf_filter_port* port, enum pwf_error error_code,
                            void* user_data)
{
    (void)filter;
    PWF_ASSERT(port != NULL);
    note_error(user_data, error_code);
}

static struct pwf_stream* open_stream(struct consumer* c, int width, int height, bool dmabuf)
{
    consumer_init(c, width, height);
    struct pwf_stream* s = pwf_stream_create(PWF_DATA_VIDEO, dmabuf ? on_dmabuf_data : on_cpu_data, c);
    PWF_ASSERT(s != NULL);
    PWF_ASSERT_EQ(pwf_stream_set_error_callback(s, on_stream_error), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_set_autoconnect(s, false), PWF_OK);
    const struct pwf_video_config cfg = { .width = width, .height = height, .pixel_format = "RGB", .fps = 30 };
    const struct pwf_buffer_opts opts = { .memory = PWF_BUFFER_MEMORY_DMABUF };
    PWF_ASSERT_EQ(pwf_stream_set_video_config_ex(s, &cfg, dmabuf ? &opts : NULL), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_start(s), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(s, pwf_test_source_name()), PWF_OK);
    return s;
}

static struct pwf_filter* open_filter(struct consumer* c, int width, int height)
{
    consumer_init(c, width, height);
    struct pwf_filter* f = pwf_filter_create("pwf-test-shared-format", on_filter, c);
    PWF_ASSERT(f != NULL);
    PWF_ASSERT_EQ(pwf_filter_set_error_callback(f, on_filter_error), PWF_OK);
    const struct pwf_video_config cfg = { .width = width, .height = height, .pixel_format = "RGB", .fps = 30 };
    struct pwf_filter_port* port = pwf_filter_add_video_port(f, PWF_FILTER_PORT_INPUT, &cfg);
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(pwf_filter_start(f), PWF_OK);
    PWF_ASSERT_EQ(pwf_filter_port_link(port, pwf_test_source_name()), PWF_OK);
    return f;
}

/* Sharing works when the late consumer asks for what the source runs. */
static void test_matching_consumers_share(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false);
    pwf_test_expect_at_least(&a.frames, 3);
    struct pwf_stream* late = open_stream(&b, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false);
    struct pwf_filter* filter = open_filter(&p, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT);
    pwf_test_expect_at_least(&b.frames, 3);
    pwf_test_expect_at_least(&p.frames, 3);

    for (struct consumer* c = &a; c; c = (c == &a) ? &b : (c == &b) ? &p : NULL) {
        PWF_ASSERT_EQ(atomic_load(&c->errors), 0);
        PWF_ASSERT_EQ(atomic_load(&c->wrong_size), 0);
    }

    pwf_filter_destroy(filter);
    pwf_stream_destroy(late);
    pwf_stream_destroy(first);
    pwf_test_source_stop(&src);
}

/* A late consumer asking for another size gets no frames and is told why,
 * and gets its own size once it is the only consumer left. */
static void test_mismatched_consumer(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false);
    pwf_test_expect_at_least(&a.frames, 3);

    struct pwf_stream* late = open_stream(&b, PWF_TEST_SOURCE_SMALL_WIDTH, PWF_TEST_SOURCE_SMALL_HEIGHT, false);
    pwf_test_expect_count(&b.errors, 1);
    PWF_ASSERT_EQ(atomic_load(&b.last_error), PWF_ERR_INVALID_FORMAT);
    PWF_ASSERT_EQ(atomic_load(&b.frames), 0);

    /* The source still runs the other size, so a restart reports again. */
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    pwf_test_expect_count(&b.errors, 2);
    PWF_ASSERT_EQ(atomic_load(&b.frames), 0);

    struct pwf_filter* filter = open_filter(&p, PWF_TEST_SOURCE_SMALL_WIDTH, PWF_TEST_SOURCE_SMALL_HEIGHT);
    pwf_test_expect_count(&p.errors, 1);
    PWF_ASSERT_EQ(atomic_load(&p.last_error), PWF_ERR_INVALID_FORMAT);
    PWF_ASSERT_EQ(atomic_load(&p.frames), 0);

    /* The first consumer is unaffected. */
    int before = atomic_load(&a.frames);
    pwf_test_expect_at_least(&a.frames, before + 3);
    PWF_ASSERT_EQ(atomic_load(&a.errors), 0);
    PWF_ASSERT_EQ(atomic_load(&a.wrong_size), 0);

    /* With every other link gone the source negotiates afresh. */
    pwf_filter_destroy(filter);
    pwf_stream_destroy(first);
    PWF_ASSERT_EQ(pwf_stream_unlink(late), PWF_OK);
    usleep(200 * 1000);
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_OK);
    pwf_test_expect_at_least(&b.frames, 3);
    PWF_ASSERT_EQ(src.width, PWF_TEST_SOURCE_SMALL_WIDTH);
    PWF_ASSERT_EQ(atomic_load(&b.errors), 2);
    PWF_ASSERT_EQ(atomic_load(&b.wrong_size), 0);

    pwf_stream_destroy(late);
    pwf_test_source_stop(&src);
}

/* A CPU consumer that joins a source a DMABUF consumer settled on memory
 * nothing can map gets no frames, and is told so instead of left waiting. */
static void test_unmappable_late_consumer(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true, .unmappable_dmabuf = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, true);
    pwf_test_expect_at_least(&a.frames, 3);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 4);

    struct pwf_stream* late = open_stream(&b, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false);
    pwf_test_expect_count(&b.errors, 1);
    PWF_ASSERT_EQ(atomic_load(&b.last_error), PWF_ERR_SOURCE_UNAVAILABLE);
    PWF_ASSERT_EQ(atomic_load(&b.frames), 0);

    struct pwf_filter* filter = open_filter(&p, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT);
    pwf_test_expect_count(&p.errors, 1);
    PWF_ASSERT_EQ(atomic_load(&p.last_error), PWF_ERR_SOURCE_UNAVAILABLE);
    PWF_ASSERT_EQ(atomic_load(&p.frames), 0);

    PWF_ASSERT_EQ(atomic_load(&a.errors), 0);

    pwf_filter_destroy(filter);
    pwf_stream_destroy(late);
    pwf_stream_destroy(first);
    pwf_test_source_stop(&src);
}

int main(void)
{
    pw_init(NULL, NULL);
    test_matching_consumers_share();
    test_mismatched_consumer();
    test_unmappable_late_consumer();
    pw_deinit();
    return 0;
}
