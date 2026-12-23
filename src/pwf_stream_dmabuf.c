/* SPDX-License-Identifier: MIT */

#include <spa/pod/builder.h>

#include "pwf_dmabuf_internal.h"
#include "pwf_log_internal.h"
#include "pwf_spa_format_internal.h"
#include "pwf_stream_internal.h"

void pwf_stream_dmabuf_update_params(struct pwf_stream* stream)
{
    if (!stream || !stream->use_dmabuf)
        return;

    uint8_t buffer[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod* params[1];
    params[0] = pwf_spa_build_dmabuf_buffers(&b, 0);

    pw_stream_update_params(stream->pw_stream, params, 1);
}

void pwf_stream_dmabuf_log_unavailable(struct pwf_stream* stream)
{
    if (!stream || !stream->use_dmabuf)
        return;
    pwf_log_warning("stream: could not negotiate DMABUF with its source; "
                    "the stream will deliver no frames");
}

void pwf_stream_dmabuf_on_add_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_stream* stream = data;
    if (!stream->use_dmabuf || stream->dmabuf_unusable || pwf_dmabuf_buffer_present(buffer->buffer))
        return;
    stream->dmabuf_unusable = true;
    pwf_stream_dmabuf_schedule_report(stream);
}

void pwf_stream_dmabuf_on_remove_buffer(void* data, struct pw_buffer* buffer)
{
    struct pwf_stream* stream = data;
    (void)buffer;
    stream->dmabuf_unusable = false;
}

void pwf_stream_dmabuf_schedule_report(struct pwf_stream* stream)
{
    if (stream->dmabuf_unusable && stream->dmabuf_timer)
        pwf_dmabuf_arm_report(stream->conn.loop, stream->dmabuf_timer);
}

void pwf_stream_dmabuf_on_report(void* data, uint64_t expirations)
{
    struct pwf_stream* stream = data;
    (void)expirations;
    /* Buffers can arrive before the start; pwf_stream_start() asks again. */
    if (!stream->dmabuf_unusable || stream->state != PWF_STREAM_STATE_RUNNING)
        return;

    stream->state = PWF_STREAM_STATE_STOPPED;
    pwf_log_warning("stream: the source is shared and already uses buffers that are not DMABUF; "
                    "the stream will deliver no frames");
    if (stream->error_cb)
        stream->error_cb(stream, PWF_ERR_SOURCE_UNAVAILABLE, stream->user_data);
}

size_t pwf_stream_buffer_get_dmabuf_planes(const struct pwf_stream_buffer* buf, struct pwf_dmabuf_plane* planes,
                                           size_t planes_len)
{
    if (!buf)
        return 0;
    struct pwf_stream* stream = buf->stream;
    if (!stream || !stream->current_dmabuf_buf)
        return 0;

    stream->dmabuf_retrieved = true;
    return pwf_dmabuf_extract_planes(stream->current_dmabuf_buf, planes, planes_len);
}
