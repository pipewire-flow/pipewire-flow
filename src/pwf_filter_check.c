/* SPDX-License-Identifier: MIT */

/* A shared source hands every later consumer the format and buffers the first
 * one settled, without an error; these checks catch a port that cannot use them. */

#include <stdio.h>

#include "pwf_dmabuf_internal.h"
#include "pwf_filter_internal.h"
#include "pwf_log_internal.h"
#include "pwf_report_internal.h"

static bool pwf_filter_port_is_video_input(const struct pwf_filter_port* port)
{
    return port && port->media_type == PWF_DATA_VIDEO && port->direction == PWF_FILTER_PORT_INPUT;
}

/* A device's DSP format (one mono F32 channel per port) is kept as
 * SPA_AUDIO_FORMAT_DSP_F32 with one channel, for the log. */
static bool pwf_filter_parse_audio(const struct spa_pod* param, struct pwf_filter_audio_port_state* got)
{
    uint32_t media_type, media_subtype;
    struct spa_audio_info_raw info;
    if (!param || spa_format_parse(param, &media_type, &media_subtype) < 0 || media_type != SPA_MEDIA_TYPE_audio)
        return false;
    if (media_subtype == SPA_MEDIA_SUBTYPE_dsp) {
        got->format = SPA_AUDIO_FORMAT_DSP_F32;
        got->channels = 1;
        return true;
    }
    if (media_subtype != SPA_MEDIA_SUBTYPE_raw || spa_format_audio_raw_parse(param, &info) < 0)
        return false;
    got->format = info.format;
    got->sample_rate = (int)info.rate;
    got->channels = (int)info.channels;
    return true;
}

static void pwf_filter_note_change(struct pwf_filter* filter, bool unusable)
{
    if (unusable)
        pwf_arm_report(filter->conn.loop, filter->report_timer);
    pw_thread_loop_signal(filter->conn.loop, false);
}

/* An output port cannot withhold what it writes, so a consumer that imposed
 * another format is only logged. */
static void pwf_filter_check_output_format(struct pwf_filter_port* port, const struct spa_pod* param)
{
    struct pwf_spa_video_desc got = { 0 };
    if (port->media_type != PWF_DATA_VIDEO || !pwf_spa_video_desc_parse(param, &got) ||
        pwf_spa_video_desc_equal(&got, &port->config.video))
        return;
    const struct pwf_spa_video_desc* want = &port->config.video;
    pwf_log_warning("filter '%s': a video output port negotiated %s %ux%u, not the %s %ux%u it asked for; its "
                    "consumer was already configured",
                    port->filter->name ? port->filter->name : "pwf-filter", pwf_spa_video_desc_format_name(&got),
                    got.width, got.height, pwf_spa_video_desc_format_name(want), want->width, want->height);
}

void pwf_filter_check_format(struct pwf_filter* filter, struct pwf_filter_port* port, const struct spa_pod* param)
{
    if (!port)
        return;
    if (port->direction == PWF_FILTER_PORT_OUTPUT) {
        pwf_filter_check_output_format(port, param);
        return;
    }

    bool mismatch;
    if (port->media_type == PWF_DATA_VIDEO) {
        struct pwf_spa_video_desc got = { 0 };
        bool known = pwf_spa_video_desc_parse(param, &got);
        mismatch = !known || !pwf_spa_video_desc_equal(&got, &port->config.video);
        port->negotiated.video = got;
    } else if (port->media_type == PWF_DATA_AUDIO) {
        struct pwf_filter_audio_port_state got = { 0 };
        const struct pwf_filter_audio_port_state* want = &port->config.audio;
        bool known = pwf_filter_parse_audio(param, &got);
        mismatch = !known || got.format != want->format || got.sample_rate != want->sample_rate ||
                   got.channels != want->channels;
        port->negotiated.audio = got;
    } else {
        return;
    }
    atomic_store(&port->format_mismatch, mismatch);
    pwf_filter_note_change(filter, mismatch);
}

static void pwf_filter_drop_hold(struct pwf_filter_port* port)
{
    port->held = NULL;
    port->has_held = false;
    port->held_data = NULL;
    port->held_dmabuf_buf = NULL;
}

void pwf_filter_on_add_buffer(void* data, void* port_data, struct pw_buffer* buffer)
{
    struct pwf_filter* filter = data;
    struct pwf_filter_port* port = port_data;
    if (!pwf_filter_port_is_video_input(port) || port->buffers_unusable)
        return;

    if (pwf_buffer_deliverable(buffer->buffer, port->use_dmabuf))
        return;
    port->buffers_unusable = true;
    pwf_filter_note_change(filter, true);
}

void pwf_filter_on_remove_buffer(void* data, void* port_data, struct pw_buffer* buffer)
{
    struct pwf_filter* filter = data;
    struct pwf_filter_port* port = port_data;
    if (!port)
        return;
    port->buffers_unusable = false;
    if (port->held == buffer)
        pwf_filter_drop_hold(port);
    pw_thread_loop_signal(filter->conn.loop, false);
}

enum pwf_error pwf_filter_port_unusable_code(const struct pwf_filter_port* port)
{
    if (atomic_load(&port->format_mismatch))
        return PWF_ERR_INVALID_FORMAT;
    if (port->buffers_unusable)
        return PWF_ERR_SOURCE_UNAVAILABLE;
    return PWF_OK;
}

void pwf_filter_port_log_unusable(const struct pwf_filter_port* port, const char* outcome)
{
    const char* name = port->filter->name ? port->filter->name : "pwf-filter";
    if (atomic_load(&port->format_mismatch) && port->media_type == PWF_DATA_AUDIO) {
        const struct pwf_filter_audio_port_state* got = &port->negotiated.audio;
        const struct pwf_filter_audio_port_state* want = &port->config.audio;
        char running[48];
        if (got->format == SPA_AUDIO_FORMAT_DSP_F32)
            snprintf(running, sizeof(running), "mono F32 DSP ports");
        else if (got->channels == 0)
            snprintf(running, sizeof(running), "a format the port cannot read");
        else
            snprintf(running, sizeof(running), "%s %d Hz %d ch", pwf_spa_audio_format_name(got->format),
                     got->sample_rate, got->channels);
        pwf_log_warning("filter '%s': an audio port's source is shared and already runs %s, not the %s %d Hz %d ch "
                        "the port asked for; %s",
                        name, running, pwf_spa_audio_format_name(want->format), want->sample_rate, want->channels,
                        outcome);
    } else if (atomic_load(&port->format_mismatch)) {
        const struct pwf_spa_video_desc* got = &port->negotiated.video;
        const struct pwf_spa_video_desc* want = &port->config.video;
        pwf_log_warning("filter '%s': a video port's source is shared and already runs %s %ux%u, not the %s %ux%u "
                        "the port asked for; %s",
                        name, pwf_spa_video_desc_format_name(got), got->width, got->height,
                        pwf_spa_video_desc_format_name(want), want->width, want->height, outcome);
    } else if (port->buffers_unusable && port->use_dmabuf) {
        pwf_log_warning("filter '%s': a DMABUF video port's source is shared and already uses buffers that are not "
                        "DMABUF; %s", name, outcome);
    } else if (port->buffers_unusable) {
        pwf_log_warning("filter '%s': a video port's source is shared and already uses DMABUF buffers that cannot "
                        "be mapped; %s", name, outcome);
    }
}

int pwf_filter_port_await_usable(struct pwf_filter_port* port)
{
    struct pw_thread_loop* loop = port->filter->conn.loop;
    struct timespec deadline;
    pw_thread_loop_get_time(loop, &deadline, PWF_REPORT_DELAY_NSEC);
    /* Only buffers are replaced on their own; a format mismatch is settled. */
    while (pwf_filter_port_unusable_code(port) == PWF_ERR_SOURCE_UNAVAILABLE) {
        if (pw_thread_loop_timed_wait_full(loop, &deadline) < 0)
            break;
    }
    return pwf_filter_port_unusable_code(port);
}

void pwf_filter_rearm_reports(struct pwf_filter* filter)
{
    bool any = false;
    for (size_t i = 0; i < filter->n_ports; i++) {
        struct pwf_filter_port* port = filter->ports[i];
        if (pwf_filter_port_unusable_code(port) != PWF_OK) {
            port->unusable_reported = false;
            any = true;
        }
    }
    if (any)
        pwf_arm_report(filter->conn.loop, filter->report_timer);
}

void pwf_filter_on_report(void* data, uint64_t expirations)
{
    struct pwf_filter* filter = data;
    (void)expirations;
    /* Also keeps this off the port list while pwf_filter_destroy() frees it. */
    if (filter->state != PWF_FILTER_STATE_RUNNING)
        return;
    for (size_t i = 0; i < filter->n_ports; i++) {
        struct pwf_filter_port* port = filter->ports[i];
        enum pwf_error code = pwf_filter_port_unusable_code(port);
        /* Not reported during a link call (it returns the error), after the
         * application's own unlink or a lost source (loss_reported), or twice. */
        if (code == PWF_OK || port->link_wait || port->loss_reported || port->unusable_reported)
            continue;
        port->unusable_reported = true;
        pwf_filter_port_log_unusable(port, "the port will deliver no buffers");
        if (filter->error_cb)
            filter->error_cb(filter, port, code, filter->user_data);
    }
}
