/* SPDX-License-Identifier: MIT */

/* Whitebox checks behind consumers of a shared source: what counts as the
 * format a consumer asked for, and that a held buffer PipeWire takes back is
 * forgotten rather than re-presented. */

#include <string.h>

#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>

#include "pwf/pwf_filter.h"
#include "pwf_filter_internal.h"
#include "pwf_spa_format_internal.h"
#include "pwf_test.h"

static struct pwf_spa_video_desc parsed(const struct spa_pod* param)
{
    struct pwf_spa_video_desc desc;
    PWF_ASSERT(pwf_spa_video_desc_parse(param, &desc));
    return desc;
}

static struct pwf_spa_video_desc wanted(const char* pixel_format, int width, int height)
{
    const struct pwf_video_config cfg = { .width = width, .height = height, .pixel_format = pixel_format };
    enum spa_video_format fmt = SPA_VIDEO_FORMAT_ENCODED;
    if (!pwf_spa_pixel_format_is_mjpg(pixel_format) && !pwf_spa_pixel_format_is_h264(pixel_format))
        fmt = pwf_spa_lookup_pixel_format(pixel_format);
    struct pwf_spa_video_desc desc;
    pwf_spa_video_desc_from_config(&desc, &cfg, fmt);
    return desc;
}

static void test_video_desc(void)
{
    uint8_t storage[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));

    /* A negotiated raw format matches the request it came from, whatever the rate. */
    struct spa_video_info_raw raw = { .format = SPA_VIDEO_FORMAT_YUY2, .size = SPA_RECTANGLE(640, 480),
                                      .framerate = SPA_FRACTION(15, 1) };
    struct pwf_spa_video_desc got = parsed(spa_format_video_raw_build(&b, SPA_PARAM_Format, &raw));
    struct pwf_spa_video_desc want = wanted("YUYV", 640, 480);
    PWF_ASSERT(pwf_spa_video_desc_equal(&got, &want));
    PWF_ASSERT(strcmp(pwf_spa_video_desc_format_name(&got), "YUYV") == 0);

    /* Another size, or another raw layout, does not. */
    want = wanted("YUYV", 320, 240);
    PWF_ASSERT(!pwf_spa_video_desc_equal(&got, &want));
    want = wanted("NV12", 640, 480);
    PWF_ASSERT(!pwf_spa_video_desc_equal(&got, &want));

    /* MJPG and H264 share no raw layout, so the subtype tells them apart. */
    struct spa_video_info_mjpg mjpg = { .size = SPA_RECTANGLE(640, 480), .framerate = SPA_FRACTION(30, 1) };
    struct spa_video_info_h264 h264 = { .size = SPA_RECTANGLE(640, 480), .framerate = SPA_FRACTION(30, 1) };
    struct pwf_spa_video_desc got_mjpg = parsed(spa_format_video_mjpg_build(&b, SPA_PARAM_Format, &mjpg));
    struct pwf_spa_video_desc got_h264 = parsed(spa_format_video_h264_build(&b, SPA_PARAM_Format, &h264));
    want = wanted("MJPG", 640, 480);
    PWF_ASSERT(pwf_spa_video_desc_equal(&got_mjpg, &want));
    PWF_ASSERT(!pwf_spa_video_desc_equal(&got_h264, &want));
    PWF_ASSERT(strcmp(pwf_spa_video_desc_format_name(&got_mjpg), "MJPG") == 0);
    PWF_ASSERT(strcmp(pwf_spa_video_desc_format_name(&got_h264), "H264") == 0);

    /* Anything that is not video is not a video format to compare. */
    struct spa_audio_info_raw audio = { .format = SPA_AUDIO_FORMAT_S16, .rate = 48000, .channels = 2 };
    struct pwf_spa_video_desc unused;
    PWF_ASSERT(!pwf_spa_video_desc_parse(spa_format_audio_raw_build(&b, SPA_PARAM_Format, &audio), &unused));
    PWF_ASSERT(!pwf_spa_video_desc_parse(NULL, &unused));
}

static void on_process(struct pwf_filter* filter, struct pwf_filter_port_buffer* buffers, size_t n_buffers,
                       void* user_data)
{
    (void)filter;
    (void)buffers;
    (void)n_buffers;
    (void)user_data;
}

/* A held buffer that PipeWire removes is dropped from the hold, so it is not
 * re-presented from freed memory nor queued back to a pool it left. */
static void test_removed_held_buffer(void)
{
    struct pwf_filter* f = pwf_filter_create("pwf-test-removed-hold", on_process, NULL);
    PWF_ASSERT(f != NULL);
    const struct pwf_video_config cfg = { .width = 64, .height = 48, .pixel_format = "RGB" };
    struct pwf_filter_port* port = pwf_filter_add_video_port(f, PWF_FILTER_PORT_INPUT, &cfg);
    PWF_ASSERT(port != NULL);

    static uint8_t frame[16];
    struct pw_buffer held = { 0 }, other = { 0 };
    port->held = &held;
    port->has_held = true;
    port->held_data = frame;
    port->held_size = sizeof(frame);

    pwf_filter_on_remove_buffer(f, port, &other);
    PWF_ASSERT(port->held == &held);
    PWF_ASSERT(port->has_held);

    pwf_filter_on_remove_buffer(f, port, &held);
    PWF_ASSERT(port->held == NULL);
    PWF_ASSERT(!port->has_held);
    PWF_ASSERT(port->held_data == NULL);

    pwf_filter_destroy(f);
}

int main(void)
{
    test_video_desc();
    test_removed_held_buffer();
    return 0;
}
