/* SPDX-License-Identifier: MIT */

/* One pwf filter's output ports linked to another's inputs, with no device
 * in between to size the buffers. */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "pwf/pwf_filter.h"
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

int main(void)
{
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

    usleep(200 * 1000); /* until the server has registered the producer's ports */
    for (int k = 0; k < N_KINDS; k++) {
        char target[80];
        snprintf(target, sizeof(target), "%s:pwf_port_%d", name, k);
        PWF_ASSERT_EQ(pwf_filter_port_link(in_ports[k], target), PWF_OK);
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
