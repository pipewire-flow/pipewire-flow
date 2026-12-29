/* SPDX-License-Identifier: MIT */

#include "pwf_test_source.h"

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#include "pwf_test.h"

#define PWF_TEST_SOURCE_PERIOD_NSEC (33 * SPA_NSEC_PER_MSEC)

const char* pwf_test_source_name(void)
{
    static char name[48];
    if (!name[0])
        snprintf(name, sizeof(name), "pwf-test-shared-source-%d", (int)getpid());
    return name;
}

static void src_param_changed(void* data, uint32_t id, const struct spa_pod* param)
{
    struct pwf_test_source* src = data;
    if (id != SPA_PARAM_Format || !param)
        return;
    struct spa_video_info_raw info;
    PWF_ASSERT(spa_format_video_raw_parse(param, &info) >= 0);
    src->width = (int)info.size.width;
    src->height = (int)info.size.height;

    int stride = src->width * 3;
    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    /* The count is the one PipeWire's V4L2 source offers. */
    const struct spa_pod* params[1] = { spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers,  SPA_POD_CHOICE_RANGE_Int(4, 1, 32),
        SPA_PARAM_BUFFERS_blocks,   SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size,     SPA_POD_Int(stride * src->height),
        SPA_PARAM_BUFFERS_stride,   SPA_POD_Int(stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_DmaBuf))) };
    pw_stream_update_params(src->stream, params, 1);
}

static void src_add_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_test_source* src = data;
    struct spa_data* d = &buffer->buffer->datas[0];
    bool dmabuf = d->type & (1u << SPA_DATA_DmaBuf);
    uint32_t size = (uint32_t)(src->width * 3 * src->height);
    d->type = dmabuf ? SPA_DATA_DmaBuf : SPA_DATA_MemFd;
    d->flags = SPA_DATA_FLAG_READWRITE;
    if (!dmabuf || !src->unmappable_dmabuf)
        d->flags |= SPA_DATA_FLAG_MAPPABLE;
    d->fd = memfd_create("pwf-test", MFD_CLOEXEC);
    PWF_ASSERT(d->fd >= 0);
    PWF_ASSERT_EQ(ftruncate((int)d->fd, size), 0);
    d->mapoffset = 0;
    d->maxsize = size;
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

static void src_process(void* data)
{
    struct pwf_test_source* src = data;
    struct pw_buffer* b = pw_stream_dequeue_buffer(src->stream);
    if (!b)
        return;
    struct spa_data* d = &b->buffer->datas[0];
    d->chunk->offset = 0;
    d->chunk->stride = src->width * 3;
    d->chunk->size = d->maxsize;
    pw_stream_queue_buffer(src->stream, b);
    atomic_fetch_add(&src->n_frames, 1);
}

static const struct pw_stream_events src_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = src_param_changed,
    .add_buffer = src_add_buffer,
    .remove_buffer = src_remove_buffer,
    .process = src_process,
};

/* The source drives the graph, so a cycle only runs when it asks for one. */
static void src_on_timer(void* data, uint64_t expirations)
{
    struct pwf_test_source* src = data;
    (void)expirations;
    if (pw_stream_get_state(src->stream, NULL) == PW_STREAM_STATE_STREAMING)
        pw_stream_trigger_process(src->stream);
}

void pwf_test_source_start(struct pwf_test_source* src, const struct pwf_test_source_opts* opts)
{
    memset(src, 0, sizeof(*src));
    src->unmappable_dmabuf = opts && opts->unmappable_dmabuf;
    src->loop = pw_thread_loop_new("pwf-test-source", NULL);
    PWF_ASSERT(src->loop != NULL);
    const char* name = pwf_test_source_name();
    src->stream = pw_stream_new_simple(pw_thread_loop_get_loop(src->loop), name,
        pw_properties_new(PW_KEY_NODE_NAME, name, PW_KEY_MEDIA_CLASS, "Video/Source", NULL),
        &src_events, src);
    PWF_ASSERT(src->stream != NULL);

    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_rectangle big = SPA_RECTANGLE(PWF_TEST_SOURCE_WIDTH, PWF_TEST_SOURCE_HEIGHT);
    struct spa_rectangle small = SPA_RECTANGLE(PWF_TEST_SOURCE_SMALL_WIDTH, PWF_TEST_SOURCE_SMALL_HEIGHT);
    struct spa_fraction rate = SPA_FRACTION(30, 1);
    const struct spa_pod* params[1] = { spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType,       SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype,    SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format,    SPA_POD_Id(SPA_VIDEO_FORMAT_RGB),
        SPA_FORMAT_VIDEO_size,      SPA_POD_CHOICE_ENUM_Rectangle(3, &big, &big, &small),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate)) };
    PWF_ASSERT(pw_stream_connect(src->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                 PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS, params, 1) >= 0);

    if (opts && opts->produce) {
        struct timespec period = { .tv_sec = 0, .tv_nsec = PWF_TEST_SOURCE_PERIOD_NSEC };
        src->timer = pw_loop_add_timer(pw_thread_loop_get_loop(src->loop), src_on_timer, src);
        PWF_ASSERT(src->timer != NULL);
        pw_loop_update_timer(pw_thread_loop_get_loop(src->loop), src->timer, &period, &period, false);
    }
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

void pwf_test_source_stop(struct pwf_test_source* src)
{
    pw_thread_loop_lock(src->loop);
    if (src->timer)
        pw_loop_destroy_source(pw_thread_loop_get_loop(src->loop), src->timer);
    pw_stream_destroy(src->stream);
    pw_thread_loop_unlock(src->loop);
    pw_thread_loop_stop(src->loop);
    pw_thread_loop_destroy(src->loop);
}

void pwf_test_expect_count(atomic_int* value, int want)
{
    for (int i = 0; i < 300 && atomic_load(value) < want; i++)
        usleep(10 * 1000);
    usleep(700 * 1000); /* longer than the report delay */
    if (atomic_load(value) != want)
        fprintf(stderr, "got %d, want %d\n", atomic_load(value), want);
    PWF_ASSERT_EQ(atomic_load(value), want);
}

void pwf_test_expect_at_least(atomic_int* value, int min)
{
    for (int i = 0; i < 300 && atomic_load(value) < min; i++)
        usleep(10 * 1000);
    if (atomic_load(value) < min)
        fprintf(stderr, "got %d, want at least %d\n", atomic_load(value), min);
    PWF_ASSERT(atomic_load(value) >= min);
}
