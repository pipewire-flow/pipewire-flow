/* SPDX-License-Identifier: MIT */

/* Links consumers to one virtual source that allocates the way a V4L2 camera
 * does: DMABUF when the first consumer allows it, a memfd otherwise. The
 * "DMABUF" here is a memfd under that label, since nothing maps it. */

#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <pipewire/pipewire.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#include "pwf/pwf_filter.h"
#include "pwf/pwf_stream.h"
#include "pwf_filter_internal.h" /* whitebox: hand over synthetic buffers */
#include "pwf_stream_internal.h"
#include "pwf_test.h"

#define SRC_WIDTH 64
#define SRC_HEIGHT 48
#define SRC_STRIDE (SRC_WIDTH * 3)
#define SRC_SIZE (SRC_STRIDE * SRC_HEIGHT)

/* Unique per process, so two runs at once do not link to each other. */
static char src_name[48];

struct source {
    struct pw_thread_loop* loop;
    struct pw_stream* stream;
    struct spa_hook listener;
    atomic_int n_buffers;
    atomic_int n_dmabuf;
};

static void src_param_changed(void* data, uint32_t id, const struct spa_pod* param)
{
    struct source* src = data;
    if (id != SPA_PARAM_Format || !param)
        return;
    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    /* The count is the one PipeWire's V4L2 source offers. */
    const struct spa_pod* params[1] = { spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers,  SPA_POD_CHOICE_RANGE_Int(4, 1, 32),
        SPA_PARAM_BUFFERS_blocks,   SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size,     SPA_POD_Int(SRC_SIZE),
        SPA_PARAM_BUFFERS_stride,   SPA_POD_Int(SRC_STRIDE),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_DmaBuf))) };
    pw_stream_update_params(src->stream, params, 1);
}

static void src_add_buffer(void* data, struct pw_buffer* buffer)
{
    struct source* src = data;
    struct spa_data* d = &buffer->buffer->datas[0];
    bool dmabuf = d->type & (1u << SPA_DATA_DmaBuf);
    d->type = dmabuf ? SPA_DATA_DmaBuf : SPA_DATA_MemFd;
    d->flags = SPA_DATA_FLAG_READWRITE | SPA_DATA_FLAG_MAPPABLE;
    d->fd = memfd_create("pwf-test", MFD_CLOEXEC);
    PWF_ASSERT(d->fd >= 0);
    PWF_ASSERT_EQ(ftruncate((int)d->fd, SRC_SIZE), 0);
    d->mapoffset = 0;
    d->maxsize = SRC_SIZE;
    d->data = NULL;
    atomic_fetch_add(&src->n_buffers, 1);
    if (dmabuf)
        atomic_fetch_add(&src->n_dmabuf, 1);
}

static void src_remove_buffer(void* data, struct pw_buffer* buffer)
{
    (void)data;
    close((int)buffer->buffer->datas[0].fd);
}

static const struct pw_stream_events src_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = src_param_changed,
    .add_buffer = src_add_buffer,
    .remove_buffer = src_remove_buffer,
};

static void source_start(struct source* src)
{
    memset(src, 0, sizeof(*src));
    src->loop = pw_thread_loop_new("pwf-test-source", NULL);
    PWF_ASSERT(src->loop != NULL);
    src->stream = pw_stream_new_simple(pw_thread_loop_get_loop(src->loop), src_name,
        pw_properties_new(PW_KEY_NODE_NAME, src_name, PW_KEY_MEDIA_CLASS, "Video/Source", NULL),
        &src_events, src);
    PWF_ASSERT(src->stream != NULL);

    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_video_info_raw info = { .format = SPA_VIDEO_FORMAT_RGB,
                                       .size = SPA_RECTANGLE(SRC_WIDTH, SRC_HEIGHT),
                                       .framerate = SPA_FRACTION(30, 1) };
    const struct spa_pod* params[1] = { spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info) };
    PWF_ASSERT(pw_stream_connect(src->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                 PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS, params, 1) >= 0);
    PWF_ASSERT_EQ(pw_thread_loop_start(src->loop), 0);

    /* Consumers can only find the node once the server has registered it. */
    enum pw_stream_state state = PW_STREAM_STATE_CONNECTING;
    for (int i = 0; i < 300 && state != PW_STREAM_STATE_PAUSED; i++) {
        usleep(10 * 1000);
        pw_thread_loop_lock(src->loop);
        state = pw_stream_get_state(src->stream, NULL);
        pw_thread_loop_unlock(src->loop);
    }
    PWF_ASSERT_EQ(state, PW_STREAM_STATE_PAUSED);
}

static void source_stop(struct source* src)
{
    pw_thread_loop_lock(src->loop);
    pw_stream_destroy(src->stream);
    pw_thread_loop_unlock(src->loop);
    pw_thread_loop_stop(src->loop);
    pw_thread_loop_destroy(src->loop);
}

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

/* Waits up to 3 seconds for `value` to reach `want`, then lets extras show up. */
static void expect_count(atomic_int* value, int want)
{
    for (int i = 0; i < 300 && atomic_load(value) < want; i++)
        usleep(10 * 1000);
    usleep(700 * 1000); /* longer than the report delay */
    if (atomic_load(value) != want)
        fprintf(stderr, "got %d, want %d\n", atomic_load(value), want);
    PWF_ASSERT_EQ(atomic_load(value), want);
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

/* DMABUF consumers that join a source already on CPU memory are told so. */
static void test_dmabuf_joins_late(void)
{
    struct source src;
    source_start(&src);

    atomic_int cpu_errors = 0, late_errors = 0, port_errors = 0;
    struct pwf_stream* cpu = open_stream(NULL, &cpu_errors);
    PWF_ASSERT_EQ(pwf_stream_start(cpu), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(cpu, src_name), PWF_OK);
    expect_count(&src.n_buffers, 4);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 0);

    struct pwf_stream* late = open_stream(&dmabuf_opts, &late_errors);
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(late, src_name), PWF_OK);
    expect_count(&late_errors, 1);

    /* The buffers are still the wrong ones, so a restart reports again. */
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    expect_count(&late_errors, 2);

    struct pwf_filter* filter = pwf_filter_create("pwf-test-shared-filter", on_filter, &port_errors);
    PWF_ASSERT(filter != NULL);
    PWF_ASSERT_EQ(pwf_filter_set_error_callback(filter, on_filter_error), PWF_OK);
    struct pwf_filter_port* port = pwf_filter_add_video_port_ex(filter, PWF_FILTER_PORT_INPUT, &cfg, &dmabuf_opts);
    PWF_ASSERT(port != NULL);
    PWF_ASSERT_EQ(pwf_filter_start(filter), PWF_OK);
    PWF_ASSERT_EQ(pwf_filter_port_link(port, src_name), PWF_OK);
    expect_count(&port_errors, 1);

    PWF_ASSERT_EQ(atomic_load(&cpu_errors), 0); /* the first consumer is unaffected */
    PWF_ASSERT_EQ(atomic_load(&src.n_buffers), 4);

    /* With every link gone the source allocates anew, for DMABUF this time. */
    pwf_filter_destroy(filter);
    pwf_stream_destroy(cpu);
    PWF_ASSERT_EQ(pwf_stream_unlink(late), PWF_OK);
    usleep(200 * 1000);
    PWF_ASSERT_EQ(pwf_stream_start(late), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(late, src_name), PWF_OK);
    expect_count(&src.n_dmabuf, 4);
    PWF_ASSERT_EQ(atomic_load(&late_errors), 2);

    pwf_stream_destroy(late);
    source_stop(&src);
}

/* A DMABUF consumer that comes first gets DMABUF, and does not shrink the
 * pool every later consumer shares. */
static void test_dmabuf_joins_first(void)
{
    struct source src;
    source_start(&src);

    atomic_int errors = 0;
    struct pwf_stream* first = open_stream(&dmabuf_opts, &errors);
    PWF_ASSERT_EQ(pwf_stream_start(first), PWF_OK);
    PWF_ASSERT_EQ(pwf_stream_link(first, src_name), PWF_OK);
    expect_count(&src.n_buffers, 4);
    PWF_ASSERT_EQ(atomic_load(&src.n_dmabuf), 4);
    PWF_ASSERT_EQ(atomic_load(&errors), 0);

    pwf_stream_destroy(first);
    source_stop(&src);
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
        pwf_stream_dmabuf_on_add_buffer(s, &buf);
        pw_thread_loop_unlock(s->conn.loop);
        pw_thread_loop_lock(f->conn.loop);
        pwf_filter_dmabuf_on_add_buffer(f, port, &buf);
        pw_thread_loop_unlock(f->conn.loop);
        usleep(50 * 1000);
        if (!stays) {
            pw_thread_loop_lock(s->conn.loop);
            pwf_stream_dmabuf_on_remove_buffer(s, &buf);
            pw_thread_loop_unlock(s->conn.loop);
            pw_thread_loop_lock(f->conn.loop);
            pwf_filter_dmabuf_on_remove_buffer(f, port, &buf);
            pw_thread_loop_unlock(f->conn.loop);
        }
        expect_count(&stream_errors, stays);
        expect_count(&port_errors, stays);
    }

    pwf_filter_destroy(f);
    pwf_stream_destroy(s);
}

int main(void)
{
    snprintf(src_name, sizeof(src_name), "pwf-test-shared-source-%d", (int)getpid());
    pw_init(NULL, NULL);
    test_brief_wrong_buffers();
    test_dmabuf_joins_first();
    test_dmabuf_joins_late();
    pw_deinit();
    return 0;
}
