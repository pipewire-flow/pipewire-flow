/* SPDX-License-Identifier: MIT */

#ifndef PWF_SPA_FORMAT_INTERNAL_H
#define PWF_SPA_FORMAT_INTERNAL_H

#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>

#include "pwf/pwf_stream.h"

/* Maps a sample format string (e.g. "S16") to its enum spa_audio_format,
 * or SPA_AUDIO_FORMAT_UNKNOWN if unrecognized. */
enum spa_audio_format pwf_spa_lookup_audio_format(const char* name);

/* Names a sample format for a log message, the reverse of
 * pwf_spa_lookup_audio_format(); "unknown" if unrecognized. */
const char* pwf_spa_audio_format_name(enum spa_audio_format format);

/* Builds the raw-audio SPA_TYPE_OBJECT_Format POD for `config`/`fmt`
 * using `b`. Shared by pwf_stream's and pwf_filter's audio format
 * setters so the SPA POD-building code exists only once. Does not
 * validate `config`. */
const struct spa_pod* pwf_spa_build_audio_format(struct spa_pod_builder* b, const struct pwf_audio_config* config,
                                                  enum spa_audio_format fmt);

/* Maps a pixel_format string (e.g. "RGB") to its enum spa_video_format,
 * or SPA_VIDEO_FORMAT_UNKNOWN if unrecognized. */
enum spa_video_format pwf_spa_lookup_pixel_format(const char* name);

/* Names a pixel format for a log message, the reverse of
 * pwf_spa_lookup_pixel_format(); "unknown" if unrecognized. */
const char* pwf_spa_pixel_format_name(enum spa_video_format format);

/* Like pwf_spa_pixel_format_name(), but NULL rather than "unknown", so a
 * caller enumerating a device can skip what it could not ask for anyway. */
const char* pwf_spa_pixel_format_name_or_null(enum spa_video_format format);

/* What a negotiated video format must match. The frame rate is left out:
 * fps == 0 lets the source choose, and real rates are not whole numbers. */
struct pwf_spa_video_desc {
    uint32_t subtype;             /* SPA_MEDIA_SUBTYPE_raw, _mjpg or _h264 */
    enum spa_video_format format; /* the raw pixel layout; SPA_VIDEO_FORMAT_ENCODED otherwise */
    uint32_t width;
    uint32_t height;
};

/* Fills `desc` with what `config` asks for, `fmt` being its resolved raw
 * layout (SPA_VIDEO_FORMAT_ENCODED for MJPG/H264). Does not validate. */
void pwf_spa_video_desc_from_config(struct pwf_spa_video_desc* desc, const struct pwf_video_config* config,
                                    enum spa_video_format fmt);

/* Reads a negotiated video Format param into `desc`. Returns false when
 * `param` is not a video format this library could have asked for. */
bool pwf_spa_video_desc_parse(const struct spa_pod* param, struct pwf_spa_video_desc* desc);

bool pwf_spa_video_desc_equal(const struct pwf_spa_video_desc* a, const struct pwf_spa_video_desc* b);

/* Names `desc`'s format for a log message, as struct pwf_video_config takes
 * it ("RGB", "MJPG", "H264", ...); "unknown" if this library has no name. */
const char* pwf_spa_video_desc_format_name(const struct pwf_spa_video_desc* desc);

/* Builds the raw-video SPA_TYPE_OBJECT_Format POD for `config`/`fmt`
 * using `b`. Shared by pwf_stream's and pwf_filter's video format
 * setters. Does not validate `config`. */
const struct spa_pod* pwf_spa_build_video_format(struct spa_pod_builder* b, const struct pwf_video_config* config,
                                                  enum spa_video_format fmt);

/* True if `name` selects MJPEG, which is not a raw pixel layout and so
 * cannot go through pwf_spa_lookup_pixel_format(). */
bool pwf_spa_pixel_format_is_mjpg(const char* name);

/* True if `name` selects H.264 encoded format. */
bool pwf_spa_pixel_format_is_h264(const char* name);

/* Builds the MJPEG SPA_TYPE_OBJECT_Format POD for `config` using `b`.
 * Shared by pwf_stream's and pwf_filter's video format setters. */
const struct spa_pod* pwf_spa_build_video_format_mjpg(struct spa_pod_builder* b, const struct pwf_video_config* config);

/* Builds the H.264 SPA_TYPE_OBJECT_Format POD for `config` using `b`.
 * Shared by pwf_stream's and pwf_filter's video format setters. */
const struct spa_pod* pwf_spa_build_video_format_h264(struct spa_pod_builder* b, const struct pwf_video_config* config);

/* Builds the SPA_TYPE_OBJECT_Format POD for a filter signal port using
 * `b`: audio/dsp media type fixed to 32-bit float, no per-instance
 * fields since there is nothing left for a caller to configure. */
const struct spa_pod* pwf_spa_build_signal_format(struct spa_pod_builder* b);

/* Builds the SPA_TYPE_OBJECT_Format POD for a filter event port using
 * `b`: application/control media type, no per-instance fields. */
const struct spa_pod* pwf_spa_build_event_format(struct spa_pod_builder* b);

/* Builds a SPA_PARAM_Buffers POD advertising DmaBuf as the only accepted
 * memory type (dataType = 1<<SPA_DATA_DmaBuf). `extra_buffers` is added to
 * the requested pool count so a held port can retain one frame while the
 * next is produced. Applied via pw_filter_update_params() in param_changed
 * (never at add time — crashes PipeWire 1.0.5). */
const struct spa_pod* pwf_spa_build_dmabuf_buffers(struct spa_pod_builder* b, unsigned int extra_buffers);

/* Builds a SPA_PARAM_Buffers POD restricting dataType to CPU-mappable
 * memory (MemPtr|MemFd), excluding DmaBuf, for a non-DMABUF port/stream. */
const struct spa_pod* pwf_spa_build_cpu_buffers(struct spa_pod_builder* b);

/* Requests SPA_META_Header on negotiated buffers, so a source that can
 * attach a capture timestamp does so. Without this the pts in
 * struct pwf_stream_buffer/struct pwf_filter_port_buffer is always -1. */
const struct spa_pod* pwf_spa_build_meta_header(struct spa_pod_builder* b);

#endif /* PWF_SPA_FORMAT_INTERNAL_H */
