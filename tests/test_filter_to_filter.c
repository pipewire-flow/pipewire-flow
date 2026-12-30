/* SPDX-License-Identifier: MIT */

/* One pwf filter's output ports linked to another's inputs, with no device
 * in between to size the buffers. */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <spa/param/buffers.h>

#include "pwf/pwf_filter.h"
#include "pwf_spa_format_internal.h"
#include "pwf_test.h"

enum { AUDIO, VIDEO, SIGNAL, EVENT, N_KINDS };
static const char* kind_names[N_KINDS] = { "audio", "video", "signal", "event" };

static struct pwf_filter_port* out_ports[N_KINDS];
static struct pwf_filter_port* in_ports[N_KINDS];
static atomic_int received[N_KINDS];

static const struct pwf_audio_config audio_cfg = { .sample_rate = 48000, .channels = 2, .format = "S16" };
static const struct pwf_video_config video_cfg = { .width = 64, .height = 48, .pixel_format = "RGB", .fps = 30 };

static void on_produce(struct pwf_filter* filter, struct pwf_filter_port_buffer* buffers, size_t n_buffers,
                       void* user_data)
{
    (void)filter;
    (void)user_data;
    static const uint8_t note_on[3] = { 0x90, 60, 100 };
    for (size_t i = 0; i < n_buffers; i++) {
        if (buffers[i].port == out_ports[EVENT]) {
            const struct pwf_event ev = { .kind = PWF_EVENT_MIDI, .data = note_on, .size = sizeof(note_on) };
            pwf_filter_port_push_event(out_ports[EVENT], &ev);
        } else if (buffers[i].data) {
            memset(buffers[i].data, 0, buffers[i].capacity);
            buffers[i].size = buffers[i].capacity;
        }
    }
}

static void on_consume(struct pwf_filter* filter, struct pwf_filter_port_buffer* buffers, size_t n_buffers,
                       void* user_data)
{
    (void)filter;
    (void)user_data;
    for (size_t i = 0; i < n_buffers; i++) {
        for (int k = 0; k < N_KINDS; k++) {
            if (buffers[i].port != in_ports[k])
                continue;
            bool got = k == EVENT ? pwf_filter_port_get_event_count(in_ports[k]) > 0
                                  : buffers[i].data && buffers[i].size > 0;
            if (got)
                atomic_fetch_add(&received[k], 1);
        }
    }
}

static void add_ports(struct pwf_filter* f, enum pwf_filter_port_direction dir, struct pwf_filter_port** ports)
{
    ports[AUDIO] = pwf_filter_add_audio_port(f, dir, &audio_cfg);
    ports[VIDEO] = pwf_filter_add_video_port(f, dir, &video_cfg);
    ports[SIGNAL] = pwf_filter_add_signal_port(f, dir);
    ports[EVENT] = pwf_filter_add_event_port(f, dir);
    for (int k = 0; k < N_KINDS; k++)
        PWF_ASSERT(ports[k] != NULL);
}

static int default_size(const struct spa_pod* param)
{
    const struct spa_pod_prop* prop = spa_pod_find_prop(param, NULL, SPA_PARAM_BUFFERS_size);
    PWF_ASSERT(prop != NULL);
    uint32_t n_values, choice;
    const struct spa_pod* values = spa_pod_get_values(&prop->value, &n_values, &choice);
    int32_t size = 0;
    PWF_ASSERT(spa_pod_get_int(values, &size) == 0);
    return size;
}

static void test_buffer_sizes(void)
{
    PWF_ASSERT_EQ(pwf_spa_video_frame_size(SPA_VIDEO_FORMAT_YUY2, 64, 48), 64u * 48 * 2);
    /* Odd sizes round each chroma plane up. */
    PWF_ASSERT_EQ(pwf_spa_video_frame_size(SPA_VIDEO_FORMAT_I420, 641, 481), 641u * 481 + 2 * 321 * 241);
    PWF_ASSERT_EQ(pwf_spa_video_frame_size(SPA_VIDEO_FORMAT_NV12, 1, 1), 3u);
    PWF_ASSERT_EQ(pwf_spa_video_frame_size(SPA_VIDEO_FORMAT_ENCODED, 16, 16), 64u * 1024);
    PWF_ASSERT_EQ(pwf_spa_video_frame_size(SPA_VIDEO_FORMAT_RGBA, 10, 10), 400u);

    uint8_t storage[256];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    PWF_ASSERT_EQ(default_size(pwf_spa_build_audio_cpu_buffers(&b, SPA_AUDIO_FORMAT_S16, 2)), 4 * 8192);
    /* Absurd channel counts clamp rather than wrap. */
    PWF_ASSERT_EQ(default_size(pwf_spa_build_audio_cpu_buffers(&b, SPA_AUDIO_FORMAT_F32, 131073)), INT32_MAX);
}

int main(void)
{
    test_buffer_sizes();

    char name[48];
    snprintf(name, sizeof(name), "pwf-test-f2f-producer-%d", (int)getpid());

    struct pwf_filter* producer = pwf_filter_create(name, on_produce, NULL);
    PWF_ASSERT(producer != NULL);
    add_ports(producer, PWF_FILTER_PORT_OUTPUT, out_ports);
    PWF_ASSERT_EQ(pwf_filter_start(producer), PWF_OK);

    struct pwf_filter* consumer = pwf_filter_create("pwf-test-f2f-consumer", on_consume, NULL);
    PWF_ASSERT(consumer != NULL);
    add_ports(consumer, PWF_FILTER_PORT_INPUT, in_ports);
    PWF_ASSERT_EQ(pwf_filter_start(consumer), PWF_OK);

    for (int k = 0; k < N_KINDS; k++) {
        char target[80];
        snprintf(target, sizeof(target), "%s:pwf_port_%d", name, k);
        /* The producer's ports reach the registry a little after it starts. */
        int res = PWF_ERR_NOT_FOUND;
        for (int i = 0; i < 300 && res == PWF_ERR_NOT_FOUND; i++) {
            res = pwf_filter_port_link(in_ports[k], target);
            if (res == PWF_ERR_NOT_FOUND)
                usleep(10 * 1000);
        }
        PWF_ASSERT_EQ(res, PWF_OK);
    }

    for (int i = 0; i < 300; i++) {
        bool all = true;
        for (int k = 0; k < N_KINDS; k++)
            all = all && atomic_load(&received[k]) >= 3;
        if (all)
            break;
        usleep(10 * 1000);
    }
    int failed = 0;
    for (int k = 0; k < N_KINDS; k++) {
        if (atomic_load(&received[k]) < 3) {
            fprintf(stderr, "%s: received %d cycles with data\n", kind_names[k], atomic_load(&received[k]));
            failed = 1;
        }
    }
    PWF_ASSERT_EQ(failed, 0);

    pwf_filter_destroy(consumer);
    pwf_filter_destroy(producer);
    return 0;
}
