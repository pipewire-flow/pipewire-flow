/* SPDX-License-Identifier: MIT */

#ifndef PWF_DMABUF_INTERNAL_H
#define PWF_DMABUF_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#include <spa/buffer/buffer.h>

#include "pwf/pwf_stream.h"

/* Whether every field of `opts` is one this version defines; NULL is valid.
 * Anything else is refused rather than ignored, so a later version can give
 * the flags, reserved words and new memory values a meaning. */
bool pwf_buffer_opts_valid(const struct pwf_buffer_opts* opts);

/* Whether `b`'s first plane is DMABUF-backed. This is the "buffer
 * present" test for a DMABUF port or stream, whose data pointer is
 * always NULL. Shared by pwf_filter and pwf_stream. */
bool pwf_dmabuf_buffer_present(struct spa_buffer* b);

/* Whether a newly added buffer can be delivered: DMABUF for a DMABUF consumer,
 * CPU-mapped otherwise (buffers are mapped before they are added). */
bool pwf_buffer_deliverable(struct spa_buffer* b, bool use_dmabuf);

/* Fills up to `planes_len` entries of `planes` with every DMABUF-typed
 * plane of `b` and returns the plane count. Shared by pwf_filter and
 * pwf_stream. */
size_t pwf_dmabuf_extract_planes(struct spa_buffer* b, struct pwf_dmabuf_plane* planes, size_t planes_len);

#endif /* PWF_DMABUF_INTERNAL_H */
