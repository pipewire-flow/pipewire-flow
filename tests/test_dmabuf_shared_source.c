/* SPDX-License-Identifier: MIT */

/* DMABUF consumers on one virtual source shared with other consumers; see
 * pwf_test_source.h for how the source allocates. */

#include <stdatomic.h>
#include <unistd.h>

#include <pipewire/pipewire.h>

#include "pwf/pwf_filter.h"
#include "pwf/pwf_stream.h"
#include "pwf_filter_internal.h" /* whitebox: hand over synthetic buffers */
#include "pwf_stream_internal.h"
#include "pwf_test.h"
#include "pwf_test_source.h"

#define SRC_WIDTH PWF_TEST_SOURCE_WIDTH
#define SRC_HEIGHT PWF_TEST_SOURCE_HEIGHT

static const struct pwf_video_config cfg = { .width = SRC_WIDTH, .height = SRC_HEIGHT,
                                             .pixel_format = "RGB", .fps = 30 };
static const struct pwf_buffer_opts dmabuf_opts = { .memory = PWF_BUFFER_MEMORY_DMABUF };

static void on_data(struct pwf_stream* stream, const struct pwf_stream_buffer* buf, void* user_data)
{
    (void)stream;
    (void)buf;
    (void)user_data;
}

static void on_stream_error(struct pwf_stream* stream, enum pwf_error error_code, void* user_data)
{
    (void)stream;
    PWF_ASSERT_EQ(error_code, PWF_ERR_SOURCE_UNAVAILABLE);
    atomic_fetch_add((atomic_int*)user_data, 1);
}

static void on_filter(struct pwf_filter* filter, struct pwf_filter_port_buffer* buffers, size_t n_buffers,
                      void* user_data)
{
    (void)filter;
    (void)buffers;
    (void)n_buffers;
    (void)user_data;
}

static void on_filter_error(struct pwf_filter* filter, struct pwf_filter_port* port, enum pwf_error error_code,
                            void* user_data)
{
    (void)filter;
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(error_code, PWF_ERR_SOURCE_UNAVAILABLE);
    atomic_fetch_add((atomic_int*)user_data, 1);
}

static struct pwf_stream* open_stream(const struct pwf_buffer_opts* opts, atomic_int* errors)
{
    struct pwf_stream* s = pwf_stream_create(PWF_DATA_VIDEO, on_data, errors);
    PWF_ASSERT(s != NULL);
    PWF_ASSERT_EQ(pwf_stream_set_error_callback(s, on_stream_error), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_set_autoconnect(s, false), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_set_video_config_ex(s, &cfg, opts), PWF_OK);
    return s;
}

/* A DMABUF consumer linking to a source already on CPU memory is refused. */
static void test_dmabuf_joins_late(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, NULL);

    atomic_int cpu_errors = 0, late_errors = 0, port_errors = 0;
    struct pwf_stream* cpu = open_stream(NULL, &cpu_errors);
    PWF_ASSERT_EQ(pwf_stream_start(cpu), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(cpu, pwf_test_source_name()), PWF_OK);
    pwf_test_expect_count(&src.n_buffers, 4);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 0);

    struct pwf_stream* late = open_stream(&dmabuf_opts, &late_errors);
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_ERR_SOURCE_UNAVAILABLE);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_ERR_SOURCE_UNAVAILABLE);
    PWF_ASSERT_EQ(pwf_stream_unlink(late), PWF_ERR_NOT_CONFIGURED);

    struct pwf_filter* filter = pwf_filter_create("pwf-test-shared-filter", on_filter, &port_errors);
    PWF_ASSERT(filter != NULL);
    PWF_ASSERT_EQ(pwf_filter_set_error_callback(filter, on_filter_error), PWF_OK);
    struct pwf_filter_port* port = pwf_filter_add_video_port_ex(filter, PWF_FILTER_PORT_INPUT, &cfg, &dmabuf_opts);
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(pwf_filter_start(filter), PWF_OK);
    PWF_ASSERT_EQ(pwf_filter_port_link(port, pwf_test_source_name()), PWF_ERR_SOURCE_UNAVAILABLE);

    usleep(700 * 1000); /* longer than the report delay: no callback follows */
    PWF_ASSERT_EQ(atomic_load(&late_errors), 0);
    PWF_ASSERT_EQ(atomic_load(&port_errors), 0);
    PWF_ASSERT_EQ(atomic_load(&cpu_errors), 0);
    PWF_ASSERT_EQ(atomic_load(&src.n_buffers), 4);

    /* With every other link gone the source allocates anew, for DMABUF this time. */
    pwf_filter_destroy(filter);
    pwf_stream_destroy(cpu);
    usleep(200 * 1000);
    PWF_ASSERT_EQ(pwf_stream_link(late, pwf_test_source_name()), PWF_OK);
    pwf_test_expect_count(&src.n_dmabuf, 4);
    PWF_ASSERT_EQ(atomic_load(&late_errors), 0);

    pwf_stream_destroy(late);
    pwf_test_source_stop(&src);
}

/* A DMABUF consumer that comes first gets DMABUF, and does not shrink the
 * pool every later consumer shares. */
static void test_dmabuf_joins_first(void)
{
    struct pwf_test_source src;
    pwf_test_source_start(&src, NULL);

    atomic_int errors = 0;
    struct pwf_stream* first = open_stream(&dmabuf_opts, &errors);
    PWF_ASSERT_EQ(pwf_stream_start(first), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(first, pwf_test_source_name()), PWF_OK);
    pwf_test_expect_count(&src.n_buffers, 4);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 4);
    PWF_ASSERT_EQ(atomic_load(&errors), 0);

    /* Unlinking clears the stream's format, which is the application's own
     * doing and no failed DMABUF negotiation; relinking works as before. */
    PWF_ASSERT_EQ(pwf_stream_unlink(first), PWF_OK);
    usleep(700 * 1000);
    PWF_ASSERT_EQ(atomic_load(&errors), 0);
    PWF_ASSERT_EQ(pwf_stream_link(first, pwf_test_source_name()), PWF_OK);
    usleep(700 * 1000);
    PWF_ASSERT_EQ(atomic_load(&errors), 0);

    pwf_stream_destroy(first);
    pwf_test_source_stop(&src);
}

/* A relink can hand over buffers that PipeWire replaces at once; only wrong
 * buffers that stay are a failure. */
static void test_brief_wrong_buffers(void)
{
    struct spa_data wrong = { .type = SPA_DATA_MemFd, .fd = -1 };
    struct spa_buffer sb = { .n_datas = 1, .datas = &wrong };
    struct pw_buffer buf = { .buffer = &sb };
    atomic_int stream_errors = 0, port_errors = 0;

    struct pwf_stream* s = open_stream(&dmabuf_opts, &stream_errors);
    PWF_ASSERT_EQ(pwf_stream_start(s), PWF_OK);
    struct pwf_filter* f = pwf_filter_create("pwf-test-brief", on_filter, &port_errors);
    PWF_ASSERT(f != NULL);
    PWF_ASSERT_EQ(pwf_filter_set_error_callback(f, on_filter_error), PWF_OK);
    struct pwf_filter_port* port = pwf_filter_add_video_port_ex(f, PWF_FILTER_PORT_INPUT, &cfg, &dmabuf_opts);
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(pwf_filter_start(f), PWF_OK);

    for (int stays = 0; stays <= 1; stays++) {
        pw_thread_loop_lock(s->conn.loop);
        pwf_stream_on_add_buffer(s, &buf);
        pw_thread_loop_unlock(s->conn.loop);
        pw_thread_loop_lock(f->conn.loop);
        pwf_filter_on_add_buffer(f, port, &buf);
        pw_thread_loop_unlock(f->conn.loop);
        usleep(50 * 1000);
        if (!stays) {
            pw_thread_loop_lock(s->conn.loop);
            pwf_stream_on_remove_buffer(s, &buf);
            pw_thread_loop_unlock(s->conn.loop);
            pw_thread_loop_lock(f->conn.loop);
            pwf_filter_on_remove_buffer(f, port, &buf);
            pw_thread_loop_unlock(f->conn.loop);
        }
        pwf_test_expect_count(&stream_errors, stays);
        pwf_test_expect_count(&port_errors, stays);
    }

    pwf_filter_destroy(f);
    pwf_stream_destroy(s);
}

int main(void)
{
    pw_init(NULL, NULL);
    test_brief_wrong_buffers();
    test_dmabuf_joins_first();
    test_dmabuf_joins_late();
    pw_deinit();
    return 0;
}
