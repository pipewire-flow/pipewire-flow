/* SPDX-License-Identifier: MIT */

/* A shared source hands every later consumer the format and buffers the first
 * one settled, without an error; these checks catch a stream that cannot use them. */

#include "pwf_dmabuf_internal.h"
#include "pwf_log_internal.h"
#include "pwf_stream_internal.h"

static bool pwf_stream_is_video_capture(const struct pwf_stream* stream)
{
    return stream->type == PWF_DATA_VIDEO && stream->direction == PWF_STREAM_DIRECTION_CAPTURE;
}

/* A link call blocks on the loop until this changes; see pwf_stream_await_usable(). */
static void pwf_stream_note_change(struct pwf_stream* stream)
{
    pwf_stream_schedule_report(stream);
    pw_thread_loop_signal(stream->conn.loop, false);
}

void pwf_stream_check_format(struct pwf_stream* stream, const struct spa_pod* param)
{
    if (!pwf_stream_is_video_capture(stream))
        return;

    struct pwf_spa_video_desc got = { 0 };
    bool known = pwf_spa_video_desc_parse(param, &got);
    bool mismatch = !known || !pwf_spa_video_desc_equal(&got, &stream->format.video);
    stream->negotiated = got;
    atomic_store(&stream->format_mismatch, mismatch);
    pwf_stream_note_change(stream);
}

void pwf_stream_on_add_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_stream* stream = data;
    if (!pwf_stream_is_video_capture(stream) || stream->buffers_unusable)
        return;

    /* A CPU stream maps its buffers before they are added, so a NULL data
     * pointer here means the memory cannot be mapped at all. */
    struct spa_buffer* b = buffer->buffer;
    bool usable = stream->use_dmabuf ? pwf_dmabuf_buffer_present(b) : (b->n_datas > 0 && b->datas[0].data != NULL);
    if (usable)
        return;
    stream->buffers_unusable = true;
    pwf_stream_note_change(stream);
}

void pwf_stream_on_remove_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_stream* stream = data;
    (void)buffer;
    stream->buffers_unusable = false;
    pw_thread_loop_signal(stream->conn.loop, false);
}

void pwf_stream_schedule_report(struct pwf_stream* stream)
{
    if (pwf_stream_unusable_code(stream) != PWF_OK && stream->report_timer)
        pwf_arm_report(stream->conn.loop, stream->report_timer);
}

enum pwf_error pwf_stream_unusable_code(const struct pwf_stream* stream)
{
    if (atomic_load(&stream->format_mismatch))
        return PWF_ERR_INVALID_FORMAT;
    if (stream->buffers_unusable)
        return PWF_ERR_SOURCE_UNAVAILABLE;
    return PWF_OK;
}

void pwf_stream_log_unusable(const struct pwf_stream* stream, const char* outcome)
{
    if (atomic_load(&stream->format_mismatch)) {
        const struct pwf_spa_video_desc* got = &stream->negotiated;
        const struct pwf_spa_video_desc* want = &stream->format.video;
        pwf_log_warning("stream: the source is shared and already runs %s %ux%u, not the %s %ux%u this stream "
                        "asked for; %s",
                        pwf_spa_video_desc_format_name(got), got->width, got->height,
                        pwf_spa_video_desc_format_name(want), want->width, want->height, outcome);
    } else if (stream->buffers_unusable && stream->use_dmabuf) {
        pwf_log_warning("stream: the source is shared and already uses buffers that are not DMABUF; %s", outcome);
    } else if (stream->buffers_unusable) {
        pwf_log_warning("stream: the source is shared and already uses DMABUF buffers that cannot be mapped; %s",
                        outcome);
    }
}

int pwf_stream_await_usable(struct pwf_stream* stream)
{
    struct timespec deadline;
    pw_thread_loop_get_time(stream->conn.loop, &deadline, PWF_REPORT_DELAY_NSEC);
    while (pwf_stream_unusable_code(stream) != PWF_OK) {
        if (pw_thread_loop_timed_wait_full(stream->conn.loop, &deadline) < 0)
            break;
    }
    return pwf_stream_unusable_code(stream);
}

void pwf_stream_on_report(void* data, uint64_t expirations)
{
    struct pwf_stream* stream = data;
    (void)expirations;
    /* Buffers can arrive before the start; pwf_stream_start() asks again. A
     * link call in progress reports through its own return value instead. */
    if (stream->state != PWF_STREAM_STATE_RUNNING || stream->linking)
        return;

    enum pwf_error code = pwf_stream_unusable_code(stream);
    if (code == PWF_OK)
        return;
    pwf_stream_log_unusable(stream, "the stream will deliver no frames");

    stream->state = PWF_STREAM_STATE_STOPPED;
    if (stream->error_cb)
        stream->error_cb(stream, code, stream->user_data);
}
