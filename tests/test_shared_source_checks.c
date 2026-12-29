/* SPDX-License-Identifier: MIT */

/* Whitebox checks behind consumers of a shared source. */

#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>

#include "pwf/pwf_filter.h"
#include "pwf_filter_internal.h"
#include "pwf_spa_format_internal.h"
#include "pwf_stream_internal.h"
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

    struct spa_video_info_raw raw = { .format = SPA_VIDEO_FORMAT_YUY2, .size = SPA_RECTANGLE(640, 480),
                                      .framerate = SPA_FRACTION(15, 1) };
    struct pwf_spa_video_desc got = parsed(spa_format_video_raw_build(&b, SPA_PARAM_Format, &raw));
    struct pwf_spa_video_desc want = wanted("YUYV", 640, 480);
    PWF_ASSERT(pwf_spa_video_desc_equal(&got, &want));
    PWF_ASSERT(strcmp(pwf_spa_video_desc_format_name(&got), "YUYV") == 0);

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

static bool audio_mismatch(struct pwf_filter* f, struct pwf_filter_port* port, const struct spa_pod* param)
{
    pw_thread_loop_lock(f->conn.loop);
    pwf_filter_check_format(f, port, param);
    pw_thread_loop_unlock(f->conn.loop);
    return atomic_load(&port->format_mismatch);
}

/* A pw_filter audio port has no converter either, so the sample format, rate
 * and channel count it is handed must be the ones it asked for. */
static void test_audio_port_check(void)
{
    struct pwf_filter* f = pwf_filter_create("pwf-test-audio-check", on_process, NULL);
    PWF_ASSERT(f != NULL);
    const struct pwf_audio_config cfg = { .sample_rate = 48000, .channels = 2, .format = "S16" };
    struct pwf_filter_port* port = pwf_filter_add_audio_port(f, PWF_FILTER_PORT_INPUT, &cfg);
    PWF_ASSERT(port != NULL);

    uint8_t storage[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_audio_info_raw same = { .format = SPA_AUDIO_FORMAT_S16, .rate = 48000, .channels = 2 };
    struct spa_audio_info_raw other_format = same, other_rate = same, other_channels = same;
    other_format.format = SPA_AUDIO_FORMAT_F32;
    other_rate.rate = 44100;
    other_channels.channels = 1;

    PWF_ASSERT(!audio_mismatch(f, port, spa_format_audio_raw_build(&b, SPA_PARAM_Format, &same)));
    PWF_ASSERT(audio_mismatch(f, port, spa_format_audio_raw_build(&b, SPA_PARAM_Format, &other_format)));
    PWF_ASSERT(strcmp(pwf_spa_audio_format_name(port->negotiated.audio.format), "F32") == 0);
    PWF_ASSERT(audio_mismatch(f, port, spa_format_audio_raw_build(&b, SPA_PARAM_Format, &other_rate)));
    PWF_ASSERT(audio_mismatch(f, port, spa_format_audio_raw_build(&b, SPA_PARAM_Format, &other_channels)));
    PWF_ASSERT(!audio_mismatch(f, port, spa_format_audio_raw_build(&b, SPA_PARAM_Format, &same)));

    struct spa_video_info_raw video = { .format = SPA_VIDEO_FORMAT_RGB, .size = SPA_RECTANGLE(64, 48) };
    PWF_ASSERT(audio_mismatch(f, port, spa_format_video_raw_build(&b, SPA_PARAM_Format, &video)));

    pwf_filter_destroy(f);
}

static void on_data(struct pwf_stream* stream, const struct pwf_stream_buffer* buf, void* user_data)
{
    (void)stream;
    (void)buf;
    (void)user_data;
}

static atomic_int g_stream_errors, g_stream_last_error;

static void on_stream_error(struct pwf_stream* stream, enum pwf_error error_code, void* user_data)
{
    (void)stream;
    (void)user_data;
    atomic_store(&g_stream_last_error, error_code);
    atomic_fetch_add(&g_stream_errors, 1);
}

/* With no link call to return it, as for an autoconnect stream, a mismatched
 * format reaches the error callback; while a link call waits, it does not. */
static void test_stream_report_path(void)
{
    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_video_info_raw other = { .format = SPA_VIDEO_FORMAT_RGB, .size = SPA_RECTANGLE(32, 24) };
    const struct spa_pod* param = spa_format_video_raw_build(&b, SPA_PARAM_Format, &other);
    const struct pwf_video_config cfg = { .width = 64, .height = 48, .pixel_format = "RGB" };

    for (int linking = 0; linking <= 1; linking++) {
        atomic_store(&g_stream_errors, 0);
        struct pwf_stream* s = pwf_stream_create(PWF_DATA_VIDEO, on_data, NULL);
        PWF_ASSERT(s != NULL);
        PWF_ASSERT_EQ(pwf_stream_set_error_callback(s, on_stream_error), PWF_OK);
        PWF_ASSERT_EQ(pwf_stream_set_autoconnect(s, false), PWF_OK);
        PWF_ASSERT_EQ(pwf_stream_set_video_config(s, &cfg), PWF_OK);
        PWF_ASSERT_EQ(pwf_stream_start(s), PWF_OK);

        pw_thread_loop_lock(s->conn.loop);
        s->linking = linking;
        pwf_stream_check_format(s, param);
        PWF_ASSERT_EQ(pwf_stream_unusable_code(s), PWF_ERR_INVALID_FORMAT);
        pw_thread_loop_unlock(s->conn.loop);
        usleep(700 * 1000);
        PWF_ASSERT_EQ(atomic_load(&g_stream_errors), linking ? 0 : 1);
        if (!linking)
            PWF_ASSERT_EQ(atomic_load(&g_stream_last_error), PWF_ERR_INVALID_FORMAT);

        pw_thread_loop_lock(s->conn.loop);
        s->linking = false;
        pw_thread_loop_unlock(s->conn.loop);
        pwf_stream_destroy(s);
    }
}

static atomic_int g_port_errors, g_port_last_error;

static void on_port_error(struct pwf_filter* filter, struct pwf_filter_port* port, enum pwf_error error_code,
                          void* user_data)
{
    (void)filter;
    (void)port;
    (void)user_data;
    atomic_store(&g_port_last_error, error_code);
    atomic_fetch_add(&g_port_errors, 1);
}

/* A mismatch report must not hide a later lost source, and a restart must
 * not turn the application's own unlink into one. */
static void test_port_report_flags(void)
{
    uint8_t storage[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_video_info_raw other = { .format = SPA_VIDEO_FORMAT_RGB, .size = SPA_RECTANGLE(32, 24) };
    const struct spa_pod* param = spa_format_video_raw_build(&b, SPA_PARAM_Format, &other);
    const struct pwf_video_config cfg = { .width = 64, .height = 48, .pixel_format = "RGB" };

    for (int own_unlink = 0; own_unlink <= 1; own_unlink++) {
        atomic_store(&g_port_errors, 0);
        struct pwf_filter* f = pwf_filter_create("pwf-test-report-flags", on_process, NULL);
        PWF_ASSERT(f != NULL);
        PWF_ASSERT_EQ(pwf_filter_set_error_callback(f, on_port_error), PWF_OK);
        struct pwf_filter_port* port = pwf_filter_add_video_port(f, PWF_FILTER_PORT_INPUT, &cfg);
        PWF_ASSERT(port != NULL);
        PWF_ASSERT_EQ(pwf_filter_start(f), PWF_OK);

        pw_thread_loop_lock(f->conn.loop);
        pwf_filter_on_param_changed(f, port, SPA_PARAM_Format, param);
        if (own_unlink) {
            port->loss_reported = true;
            pwf_filter_rearm_reports(f);
        }
        pw_thread_loop_unlock(f->conn.loop);
        usleep(700 * 1000);
        PWF_ASSERT_EQ(atomic_load(&g_port_errors), own_unlink ? 0 : 1);

        pw_thread_loop_lock(f->conn.loop);
        pwf_filter_on_param_changed(f, port, SPA_PARAM_Format, NULL);
        pw_thread_loop_unlock(f->conn.loop);
        PWF_ASSERT_EQ(atomic_load(&g_port_errors), own_unlink ? 0 : 2);
        if (!own_unlink)
            PWF_ASSERT_EQ(atomic_load(&g_port_last_error), PWF_ERR_SOURCE_UNAVAILABLE);

        pwf_filter_destroy(f);
    }
}

int main(void)
{
    test_port_report_flags();
    test_video_desc();
    test_removed_held_buffer();
    test_audio_port_check();
    test_stream_report_path();
    return 0;
}
