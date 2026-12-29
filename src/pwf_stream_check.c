/* SPDX-License-Identifier: MIT */

/* A source shared with an earlier consumer keeps the format and buffers that
 * consumer settled, and PipeWire hands them to every later consumer without
 * an error, whatever the later one asked for. These checks catch that, so a
 * stream reports why it gets nothing instead of delivering frames the
 * application cannot read, or silently delivering none. */

#include "pwf_dmabuf_internal.h"
#include "pwf_log_internal.h"
#include "pwf_stream_internal.h"

static bool pwf_stream_is_video_capture(const struct pwf_stream* stream)
{
    return stream->type == PWF_DATA_VIDEO && stream->direction == PWF_STREAM_DIRECTION_CAPTURE;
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
    if (mismatch)
        pwf_stream_schedule_report(stream);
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
    pwf_stream_schedule_report(stream);
}

void pwf_stream_on_remove_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_stream* stream = data;
    (void)buffer;
    stream->buffers_unusable = false;
}

void pwf_stream_schedule_report(struct pwf_stream* stream)
{
    if ((atomic_load(&stream->format_mismatch) || stream->buffers_unusable) && stream->report_timer)
        pwf_arm_report(stream->conn.loop, stream->report_timer);
}

void pwf_stream_on_report(void* data, uint64_t expirations)
{
    struct pwf_stream* stream = data;
    (void)expirations;
    /* Buffers can arrive before the start; pwf_stream_start() asks again. */
    if (stream->state != PWF_STREAM_STATE_RUNNING)
        return;

    enum pwf_error code;
    if (atomic_load(&stream->format_mismatch)) {
        const struct pwf_spa_video_desc* got = &stream->negotiated;
        const struct pwf_spa_video_desc* want = &stream->format.video;
        pwf_log_warning("stream: the source is shared and already runs %s %ux%u, not the %s %ux%u this stream "
                        "asked for; the stream will deliver no frames",
                        pwf_spa_video_desc_format_name(got), got->width, got->height,
                        pwf_spa_video_desc_format_name(want), want->width, want->height);
        code = PWF_ERR_INVALID_FORMAT;
    } else if (stream->buffers_unusable) {
        if (stream->use_dmabuf)
            pwf_log_warning("stream: the source is shared and already uses buffers that are not DMABUF; "
                            "the stream will deliver no frames");
        else
            pwf_log_warning("stream: the source is shared and already uses DMABUF buffers that cannot be "
                            "mapped; the stream will deliver no frames");
        code = PWF_ERR_SOURCE_UNAVAILABLE;
    } else {
        return;
    }

    stream->state = PWF_STREAM_STATE_STOPPED;
    if (stream->error_cb)
        stream->error_cb(stream, code, stream->user_data);
}
