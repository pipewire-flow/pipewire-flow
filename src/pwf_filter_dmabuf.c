/* SPDX-License-Identifier: MIT */

#include <spa/pod/builder.h>

#include "pwf_dmabuf_internal.h"
#include "pwf_filter_internal.h"
#include "pwf_log_internal.h"
#include "pwf_spa_format_internal.h"

size_t pwf_filter_port_buffer_get_dmabuf_planes(const struct pwf_filter_port_buffer* buf, struct pwf_dmabuf_plane* planes,
                                          size_t planes_len)
{
    if (!buf)
        return 0;
    struct pwf_filter_port* port = (struct pwf_filter_port*)buf->port;
    if (!port || !port->use_dmabuf || !port->current_dmabuf_buf)
        return 0;

    return pwf_dmabuf_extract_planes(port->current_dmabuf_buf, planes, planes_len);
}

void pwf_filter_dmabuf_update_params(struct pwf_filter_port* port)
{
    if (!port || !port->use_dmabuf)
        return;

    uint8_t buffer[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod* params[1];
    /* Hold retains one buffer across cycles, so ask for one extra. */
    params[0] = pwf_spa_build_dmabuf_buffers(&b, port->hold_enabled ? 1u : 0u);

    pw_filter_update_params(port->filter->pw_filter, port, params, 1);
}

void pwf_filter_dmabuf_log_unavailable(struct pwf_filter_port* port)
{
    if (!port || !port->use_dmabuf)
        return;
    pwf_log_warning("filter '%s': a DMABUF video port could not negotiate DMABUF with its "
                    "source; the port will deliver no buffers",
                    port->filter->name ? port->filter->name : "pwf-filter");
}

void pwf_filter_dmabuf_on_add_buffer(void* data, void* port_data, struct pw_buffer* buffer)
{
    struct pwf_filter* filter = data;
    struct pwf_filter_port* port = port_data;
    if (!port || !port->use_dmabuf || port->dmabuf_unusable || pwf_dmabuf_buffer_present(buffer->buffer))
        return;
    port->dmabuf_unusable = true;
    pwf_dmabuf_arm_report(filter->conn.loop, filter->dmabuf_timer);
}

void pwf_filter_dmabuf_on_remove_buffer(void* data, void* port_data, struct pw_buffer* buffer)
{
    struct pwf_filter_port* port = port_data;
    (void)data;
    (void)buffer;
    if (port)
        port->dmabuf_unusable = false;
}

void pwf_filter_dmabuf_rearm_reports(struct pwf_filter* filter)
{
    bool any = false;
    for (size_t i = 0; i < filter->n_ports; i++) {
        if (filter->ports[i]->dmabuf_unusable) {
            filter->ports[i]->loss_reported = false;
            any = true;
        }
    }
    if (any)
        pwf_dmabuf_arm_report(filter->conn.loop, filter->dmabuf_timer);
}

void pwf_filter_dmabuf_on_report(void* data, uint64_t expirations)
{
    struct pwf_filter* filter = data;
    (void)expirations;
    /* Also keeps this off the port list while pwf_filter_destroy() frees it. */
    if (filter->state != PWF_FILTER_STATE_RUNNING)
        return;
    for (size_t i = 0; i < filter->n_ports; i++) {
        struct pwf_filter_port* port = filter->ports[i];
        if (!port->dmabuf_unusable || !pwf_filter_claim_source_loss(filter, port))
            continue;
        pwf_log_warning("filter '%s': a DMABUF video port's source is shared and already uses buffers "
                        "that are not DMABUF; the port will deliver no buffers",
                        filter->name ? filter->name : "pwf-filter");
        if (filter->error_cb)
            filter->error_cb(filter, port, PWF_ERR_SOURCE_UNAVAILABLE, filter->user_data);
    }
}
