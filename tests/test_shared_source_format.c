/* SPDX-License-Identifier: MIT */

/* Consumers that join a source another consumer already configured. */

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

static struct pwf_stream* open_stream(struct consumer* c, int width, int height, bool dmabuf, int link_result)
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
    PWF_ASSERT_EQ(pwf_stream_link(s, pwf_test_source_name()), link_result);
    return s;
}

static struct pwf_filter* open_filter(struct consumer* c, int width, int height, int link_result)
{
    consumer_init(c, width, height);
    struct pwf_filter* f = pwf_filter_create("pwf-test-shared-format", on_filter, c);
    PWF_ASSERT(f != NULL);
    PWF_ASSERT_EQ(pwf_filter_set_error_callback(f, on_filter_error), PWF_OK);
    const struct pwf_video_config cfg = { .width = width, .height = height, .pixel_format = "RGB", .fps = 30 };
    struct pwf_filter_port* port = pwf_filter_add_video_port(f, PWF_FILTER_PORT_INPUT, &cfg);
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(pwf_filter_start(f), PWF_OK);
    PWF_ASSERT_EQ(pwf_filter_port_link(port, pwf_test_source_name()), link_result);
    return f;
}

/* Sharing works when the late consumer asks for what the source runs. */
static void test_matching_consumers_share(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false, PWF_OK);
    pwf_test_expect_at_least(&a.frames, 3);
    struct pwf_stream* late = open_stream(&b, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false, PWF_OK);
    struct pwf_filter* filter = open_filter(&p, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, PWF_OK);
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

/* A late consumer asking for another size is refused at link, with nothing
 * left linked, and links once it is the only consumer left. */
static void test_mismatched_consumer(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false, PWF_OK);
    pwf_test_expect_at_least(&a.frames, 3);

    struct pwf_stream* late = open_stream(&b, PWF_TEST_SOURCE_SMALL_WIDTH, PWF_TEST_SOURCE_SMALL_HEIGHT, false,
                                          PWF_ERR_INVALID_FORMAT);
    PWF_ASSERT_EQ(pwf_stream_unlink(late), PWF_ERR_NOT_CONFIGURED);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_ERR_INVALID_FORMAT);
    struct pwf_filter* filter =
        open_filter(&p, PWF_TEST_SOURCE_SMALL_WIDTH, PWF_TEST_SOURCE_SMALL_HEIGHT, PWF_ERR_INVALID_FORMAT);

    int before = atomic_load(&a.frames);
    pwf_test_expect_at_least(&a.frames, before + 3);
    usleep(700 * 1000); /* longer than the report delay: no callback follows */
    for (struct consumer* c = &a; c; c = (c == &a) ? &b : (c == &b) ? &p : NULL)
        PWF_ASSERT_EQ(atomic_load(&c->errors), 0);
    PWF_ASSERT_EQ(atomic_load(&b.frames), 0);
    PWF_ASSERT_EQ(atomic_load(&p.frames), 0);
    PWF_ASSERT_EQ(atomic_load(&a.wrong_size), 0);

    pwf_filter_destroy(filter);
    pwf_stream_destroy(first);
    usleep(200 * 1000);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_OK);
    pwf_test_expect_at_least(&b.frames, 3);
    PWF_ASSERT_EQ(src.width, PWF_TEST_SOURCE_SMALL_WIDTH);
    PWF_ASSERT_EQ(atomic_load(&b.errors), 0);
    PWF_ASSERT_EQ(atomic_load(&b.wrong_size), 0);

    pwf_stream_destroy(late);
    pwf_test_source_stop(&src);
}

/* A CPU consumer linking to a source a DMABUF consumer settled on memory
 * nothing can map is refused at link. */
static void test_unmappable_late_consumer(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, &(struct pwf_test_source_opts){ .produce = true, .unmappable_dmabuf = true });

    struct consumer a, b, p;
    struct pwf_stream* first = open_stream(&a, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, true, PWF_OK);
    pwf_test_expect_at_least(&a.frames, 3);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 4);

    struct pwf_stream* late =
        open_stream(&b, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, false, PWF_ERR_SOURCE_UNAVAILABLE);
    struct pwf_filter* filter =
        open_filter(&p, PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT, PWF_ERR_SOURCE_UNAVAILABLE);
    usleep(700 * 1000);
    for (struct consumer* c = &a; c; c = (c == &a) ? &b : (c == &b) ? &p : NULL)
        PWF_ASSERT_EQ(atomic_load(&c->errors), 0);
    PWF_ASSERT_EQ(atomic_load(&b.frames), 0);
    PWF_ASSERT_EQ(atomic_load(&p.frames), 0);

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
