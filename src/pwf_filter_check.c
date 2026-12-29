/* SPDX-License-Identifier: MIT */

/* A source shared with an earlier consumer keeps the format and buffers that
 * consumer settled, and PipeWire hands them to every later consumer without
 * an error, whatever the later one asked for. These checks catch that, so a
 * port reports why it gets nothing instead of delivering frames the
 * application cannot read, or silently delivering none. */

#include "pwf_dmabuf_internal.h"
#include "pwf_filter_internal.h"
#include "pwf_log_internal.h"

static bool pwf_filter_port_is_video_input(const struct pwf_filter_port* port)
{
    return port && port->media_type == PWF_DATA_VIDEO && port->direction == PWF_FILTER_PORT_INPUT;
}

void pwf_filter_check_format(struct pwf_filter* filter, struct pwf_filter_port* port, const struct spa_pod* param)
{
    if (!pwf_filter_port_is_video_input(port))
        return;

    struct pwf_spa_video_desc got = { 0 };
    bool known = pwf_spa_video_desc_parse(param, &got);
    bool mismatch = !known || !pwf_spa_video_desc_equal(&got, &port->config.video);
    port->negotiated = got;
    atomic_store(&port->format_mismatch, mismatch);
    if (mismatch)
        pwf_arm_report(filter->conn.loop, filter->report_timer);
}

/* Returns a held buffer's hold state to empty, so it is never re-presented or
 * queued again once PipeWire has taken the buffer back. */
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

    /* A CPU port maps its buffers before they are added, so a NULL data
     * pointer here means the memory cannot be mapped at all. */
    struct spa_buffer* b = buffer->buffer;
    bool usable = port->use_dmabuf ? pwf_dmabuf_buffer_present(b) : (b->n_datas > 0 && b->datas[0].data != NULL);
    if (usable)
        return;
    port->buffers_unusable = true;
    pwf_arm_report(filter->conn.loop, filter->report_timer);
}

void pwf_filter_on_remove_buffer(void* data, void* port_data, struct pw_buffer* buffer)
{
    struct pwf_filter_port* port = port_data;
    (void)data;
    if (!port)
        return;
    port->buffers_unusable = false;
    if (port->held == buffer)
        pwf_filter_drop_hold(port);
}

void pwf_filter_rearm_reports(struct pwf_filter* filter)
{
    bool any = false;
    for (size_t i = 0; i < filter->n_ports; i++) {
        struct pwf_filter_port* port = filter->ports[i];
        if (atomic_load(&port->format_mismatch) || port->buffers_unusable) {
            port->loss_reported = false;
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
    const char* name = filter->name ? filter->name : "pwf-filter";
    for (size_t i = 0; i < filter->n_ports; i++) {
        struct pwf_filter_port* port = filter->ports[i];
        bool mismatch = atomic_load(&port->format_mismatch);
        if ((!mismatch && !port->buffers_unusable) || !pwf_filter_claim_source_loss(filter, port))
            continue;

        enum pwf_error code;
        if (mismatch) {
            const struct pwf_spa_video_desc* got = &port->negotiated;
            const struct pwf_spa_video_desc* want = &port->config.video;
            pwf_log_warning("filter '%s': a video port's source is shared and already runs %s %ux%u, not the "
                            "%s %ux%u the port asked for; the port will deliver no buffers",
                            name, pwf_spa_video_desc_format_name(got), got->width, got->height,
                            pwf_spa_video_desc_format_name(want), want->width, want->height);
            code = PWF_ERR_INVALID_FORMAT;
        } else {
            if (port->use_dmabuf)
                pwf_log_warning("filter '%s': a DMABUF video port's source is shared and already uses buffers "
                                "that are not DMABUF; the port will deliver no buffers", name);
            else
                pwf_log_warning("filter '%s': a video port's source is shared and already uses DMABUF buffers "
                                "that cannot be mapped; the port will deliver no buffers", name);
            code = PWF_ERR_SOURCE_UNAVAILABLE;
        }
        if (filter->error_cb)
            filter->error_cb(filter, port, code, filter->user_data);
    }
}
