# Filters

`include/pwf/pwf_filter.h` adds a second handle, `struct pwf_filter*`, for
combining multiple audio/video sources into one processed output, or for
building a node other PipeWire clients can route into.

- [The filter API](#the-filter-api)
- [Signal and event ports](#signal-and-event-ports)
- [DMABUF import, hold, and cycle-rate hint](#dmabuf-import-hold-and-cycle-rate-hint)
- [Linking a port to a real device](#linking-a-port-to-a-real-device)

## The filter API

```c
struct pwf_filter* pwf_filter_create(const char* name, pwf_filter_process_func_t callback, void* user_data);
int pwf_filter_set_error_callback(struct pwf_filter* filter, pwf_filter_error_func_t callback);
struct pwf_filter_port* pwf_filter_add_audio_port(struct pwf_filter* filter, enum pwf_filter_port_direction direction, const struct pwf_audio_config* config);
struct pwf_filter_port* pwf_filter_add_video_port(struct pwf_filter* filter, enum pwf_filter_port_direction direction, const struct pwf_video_config* config);
struct pwf_filter_port* pwf_filter_add_signal_port(struct pwf_filter* filter, enum pwf_filter_port_direction direction);
struct pwf_filter_port* pwf_filter_add_event_port(struct pwf_filter* filter, enum pwf_filter_port_direction direction);
enum pwf_data_type pwf_filter_port_get_type(const struct pwf_filter_port* port);
int pwf_filter_port_push_data(struct pwf_filter_port* port, const void* data, size_t size, int64_t pts);
int pwf_filter_start(struct pwf_filter* filter);
int pwf_filter_stop(struct pwf_filter* filter, bool drain);
void pwf_filter_destroy(struct pwf_filter* filter);
```

A filter starts empty; ports are added one at a time (each as input or
output, reusing the same config structs as `pwf_stream` for audio/video),
and its `pwf_filter_process_func_t` is invoked once per cycle with every
port's buffer together, so the callback can read multiple inputs and
write one output in a single synchronized point. `pwf_filter_port_push_data()`
lets application code (for example, a `pwf_stream` capture callback) feed
a filter's input port directly, with no PipeWire-level link involved. It
is callable from any thread, including from inside the processing
callback itself; the bytes are copied and delivered on the next cycle,
and only the most recent push per port is kept. The processing cycle
runs on PipeWire's data thread and never waits for a push: a cycle that
begins while another push to the same filter is still being copied
leaves the staged data, or staged events, to the cycle after it.
`pwf_filter_port_get_type()` reports which kind a given port handle was
added as.

Each input port's `struct pwf_filter_port_buffer` also carries `pts`: the
buffer's capture timestamp in nanoseconds (from the underlying SPA
node's clock, or from the `pts` a caller passed to
`pwf_filter_port_push_data()`), or -1 if unavailable. It's always -1 on
output ports and on event ports.

**Finishing cleanly.** `pwf_filter_stop(filter, false)` pauses immediately,
which can cut off the last buffer or two already queued — usually a few
tens of milliseconds. `pwf_filter_stop(filter, true)` instead blocks the
calling thread until everything already queued has actually been sent out
an output port or handed to the processing callback on an input port
before pausing, so nothing is lost. If that does not complete within a
few seconds (a lost device, for instance), a warning is logged and the
filter stops anyway.

## Signal and event ports

Beyond audio/video, a filter can also carry two more port kinds, freely
mixed with the others on the same filter and delivered through the same
callback:

- **Signal ports** (`pwf_filter_add_signal_port`) carry one continuous
  channel of raw 32-bit float values — for example, a sensor reading —
  one value per frame of each cycle, through the same `data`/`size`
  buffer fields audio/video ports already use. No format configuration
  is needed.
- **Event ports** (`pwf_filter_add_event_port`) carry zero or more
  discrete, time-stamped `struct pwf_event` items per cycle — MIDI or OSC
  messages (real wire-format bytes, for interop with other PipeWire
  MIDI/OSC clients) or property/key-value changes — read and written
  through a small accessor API instead of a raw buffer:

  ```c
  size_t pwf_filter_port_get_event_count(const struct pwf_filter_port* port);
  int pwf_filter_port_get_event(const struct pwf_filter_port* port, size_t index, struct pwf_event* out);
  int pwf_filter_port_push_event(struct pwf_filter_port* port, const struct pwf_event* event);
  ```

  On an input event port, `pwf_filter_port_push_event()` stages an event
  for delivery on the next cycle (the event-port equivalent of
  `pwf_filter_port_push_data()`); on an output event port, it must be
  called from within the processing callback and publishes the event
  when that cycle ends; anywhere else it returns `PWF_ERR_INVALID_STATE`. Neither the caller nor the library ever
  constructs or parses a PipeWire/SPA POD directly. An item another
  PipeWire client wrote in a control kind this library does not recognize
  still arrives, as `PWF_EVENT_UNKNOWN` with its raw undecoded bytes;
  that kind is read-only and is rejected if pushed.

## DMABUF import, hold, and cycle-rate hint

For zero-copy sensor-fusion bundling — combining a camera with faster
sources and handing every input to an in-process consumer each cycle — a
filter's video **input** port can import DMABUF file descriptors instead
of a CPU-mapped buffer, and any input port can *hold* its most recent
buffer across cycles where no new data arrives:

```c
enum pwf_buffer_memory { PWF_BUFFER_MEMORY_AUTO, PWF_BUFFER_MEMORY_DMABUF };
struct pwf_buffer_opts {
    enum pwf_buffer_memory memory;
    uint32_t flags;       /* must be zero */
    uint64_t reserved[4]; /* must be zero */
};
struct pwf_dmabuf_plane { int fd; uint32_t offset; uint32_t stride; uint32_t size; };

struct pwf_filter_port* pwf_filter_add_video_port_ex(struct pwf_filter* filter, enum pwf_filter_port_direction direction,
                                                     const struct pwf_video_config* config, const struct pwf_buffer_opts* opts);
size_t pwf_filter_port_buffer_get_dmabuf_planes(const struct pwf_filter_port_buffer* buf, struct pwf_dmabuf_plane* planes, size_t planes_len);
int pwf_filter_port_set_hold(struct pwf_filter_port* port, bool enable);
int pwf_filter_set_period_hint(struct pwf_filter* filter, uint32_t max_period_ns);
```

- **DMABUF import** — `pwf_filter_add_video_port_ex()` with
  `opts->memory == PWF_BUFFER_MEMORY_DMABUF` makes a video input port
  negotiate DMABUF frames (import-only; the source allocates, the filter
  consumes the fd). `opts == NULL` is exactly `pwf_filter_add_video_port()`.
  Zero-initialize `opts`: nonzero
  `flags` or `reserved` words are rejected.
  On such a port the buffer's `data` is NULL; read the frame's planes with
  `pwf_filter_port_buffer_get_dmabuf_planes()`, which returns the plane count and fills
  `fd`/`offset`/`stride`/`size` per plane. It returns 0 for a non-DMABUF
  port, never fabricating an fd. If the linked source cannot provide DMABUF,
  the port simply delivers no buffers and the condition is logged — there is
  no silent CPU-copy fallback. The `fd` is borrowed for the callback only.
  Consumers of one source share its buffers, and the first one to link
  settles their format, memory type and count. `pwf_filter_port_link()` to a
  source already running something the port cannot use returns an error and
  leaves no link: `PWF_ERR_INVALID_FORMAT` for another pixel format or frame
  size, `PWF_ERR_SOURCE_UNAVAILABLE` for CPU-mapped buffers on a DMABUF port
  or unmappable DMABUF buffers on any other. A port someone else links
  delivers no buffers and gets the same code through the error callback.
  Link the DMABUF port first and give every consumer the same format. An
  audio input port is checked the same way, for its sample format, rate and
  channel count, since a filter port has no converter to adapt them; a
  microphone another application is recording from, for one, already runs
  mono F32 DSP ports. The rules are the same as for streams; see
  [Sharing a source](streams.md#sharing-a-source).
- **Hold + freshness** — `pwf_filter_port_set_hold(port, true)` (before
  start) makes an input port re-present its single most recent buffer (the
  same DMABUF fd) on cycles with no new data, so a slow camera stays in
  every bundle alongside a faster source. Each `struct pwf_filter_port_buffer`
  carries `bool fresh` (true only for a newly arrived buffer) and
  `uint64_t seq` (advances only on new data), so the callback can tell a
  held buffer from a fresh one and count how long it has been held.
- **Cycle-rate hint** — `pwf_filter_set_period_hint()` (before start)
  expresses a preferred maximum bundling period in nanoseconds as a latency
  preference; the PipeWire graph still chooses the driving clock (a faster
  source pulls the cycle finer). `0` clears it.

### Driving the bundle with a real audio device

For the sensor-fusion pattern — a fast source setting the cycle while a
slower DMABUF camera is held between its frames — the fast source must be a
real, hardware-clocked PipeWire node, not application-pushed data
(`pwf_filter_port_push_data()` stages values but does not drive the graph).
A capture device is the practical driver.

Link it through **signal ports** (with [`pwf_filter_port_link()`](#linking-a-port-to-a-real-device)):
a signal port is a mono 32-bit-float DSP channel, which is exactly what
PipeWire exposes a capture device as, so a device's per-channel ports
(`capture_FL`, `capture_FR`, …) link to signal ports natively — one signal
port per channel for a multi-channel device. The device, being
hardware-clocked, then drives the filter's processing cycle, and a DMABUF
video input with hold enabled is re-presented (same fd, `fresh == false`) on
the cycles between camera frames.

Two things to watch:

- The filter's **audio** port (`pwf_filter_add_audio_port`) carries
  interleaved raw audio and does *not* link directly into a capture device's
  DSP graph — use signal ports for device input.
- The driver is chosen per *node*, not per port (a stereo device's `FL`/`FR`
  are one node), with exactly one driver per graph and audio nodes typically
  preferred over video, so the rest follow its clock.

## Linking a port to a real device

A filter input port can be connected straight to a capture device with a
PipeWire **core link** — no `pw-link` call and no session-manager routing
policy, so an application wires its own graph:

```c
int pwf_filter_port_link(struct pwf_filter_port* port, const char* target);
int pwf_filter_port_unlink(struct pwf_filter_port* port);
```

- **Target syntax** — `target` is a node name, an `object.serial` (a string
  of digits), or `"node:port"` to pin an exact output port on that node.
  Names are the ones `wpctl status` and `pw-cli ls Node` print. When only a
  node is named, the link goes to its first output port — `capture_FL` on a
  stereo microphone, `capture_1` on a camera — without the caller naming it.
  Name the port to choose another: a second signal port reaches the right
  channel of that microphone as `"<node>:capture_FR"`.
- **One source, several consumers** — a node name always resolves to the same
  output port, so several filters, or several ports of one filter, can link
  to one source and each receives its frames. A slow consumer falls behind on
  its own without holding the others back. The source carries one format at a
  time, though: whoever negotiates first fixes it, and a port that asked for
  something else is linked at the established format and says so in the log.
- **Call it after `pwf_filter_start()`** — this is the one port call that
  is *not* pre-start. The target is looked up in the running graph, so the
  filter's own node has to exist there first. Calling it earlier returns
  `PWF_ERR_NOT_CONFIGURED`.
- **Input ports only**, one link at a time. Linking an already-linked port
  returns `PWF_ERR_INVALID_STATE`; unlink first to re-target it.
- **The filter owns its links** — `pwf_filter_stop()` and
  `pwf_filter_destroy()` release every link, so `pwf_filter_port_unlink()`
  is only needed to re-target a port while the filter keeps running.
- **Failures are clean and synchronous** — the call blocks until the link
  negotiates. An unknown target gives `PWF_ERR_NOT_FOUND`, a format
  that cannot negotiate gives `PWF_ERR_INVALID_FORMAT`, and a link that
  does not negotiate in time gives `PWF_ERR_TIMEOUT`; in no case is a
  partial link left behind. If a linked device later
  disappears, the filter's error callback reports
  `PWF_ERR_SOURCE_UNAVAILABLE` for that port, once, and never for a
  link your own unlink, stop or destroy released.
- **Filters can link to each other** — a filter's node is named after the
  `name` given to `pwf_filter_create()`, so another filter's input port can
  link to its output port by that name.

Remember that an audio device links to a **signal** port, not an audio
port — see [the note above](#driving-the-bundle-with-a-real-audio-device).

### Matching a camera's format before adding the port

`PWF_ERR_INVALID_FORMAT` above is the failure worth designing
around, because by the time it appears the port can no longer be changed:
`pwf_filter_add_video_port()` fixes a port's format and must run *before*
`pwf_filter_start()`, while `pwf_filter_port_link()` runs after it. So the
format has to be chosen before the target is ever consulted.

Unlike a `pwf_stream`, a filter port has no converter behind it — PipeWire
wraps a stream's node in an adapter and a filter's node in nothing — so
the format a port declares must be one the device actually has, exactly.
`pwf_filter_get_target_video_formats()` closes that gap, and is called
before the port exists:

```c
struct pwf_filter* filter = pwf_filter_create("my-filter", on_process, NULL);

struct pwf_video_format_info fmts[32];
size_t n = 0;
if (pwf_filter_get_target_video_formats(filter, target, fmts, 32, &n) != PWF_OK || n == 0)
    return; /* an error means the query failed; 0 means the device named nothing usable */

struct pwf_video_config cfg = {
    .width        = fmts[0].width,
    .height       = fmts[0].height,
    .pixel_format = fmts[0].pixel_format,
    .fps          = fmts[0].n_fps ? fmts[0].fps[0] : 0,
};
struct pwf_filter_port* port = pwf_filter_add_video_port(filter, PWF_FILTER_PORT_INPUT, &cfg);

pwf_filter_start(filter);
pwf_filter_port_link(port, target);   /* same target string */
```

Pass `pwf_filter_port_link()` the same `target` string used for the query:
both resolve it the same way, so a different spelling of one device is
fine but a different device is not. `"node:port"` is accepted here and the
port half ignored, since formats belong to the node. The entry shape and
its guarantees are the same as the stream's — see
[what a camera can deliver](streams.md#what-a-camera-can-deliver) — as is
the reason there is no audio counterpart, though for filters the caveat
cuts the other way: a filter's audio port really does need to match its
source, since nothing converts for it.

## Calling the library from a callback

The process callback and the error callback run on threads the library owns,
and some calls cannot be made from there without deadlocking or tearing down
the thread they run on. Those calls are refused with
`PWF_ERR_IN_CALLBACK` and the reason is logged; `pwf_filter_destroy()`
has no return value, so it only logs and leaves the filter as it was.

| Callback | Runs on | Refused inside it |
| --- | --- | --- |
| process | PipeWire's real-time data thread | start, stop, destroy, port link and unlink, `pwf_filter_get_target_video_formats()` |
| error | the filter's loop thread | destroy, port link, `pwf_filter_get_target_video_formats()`, a draining stop |

The push, event and DMABUF calls are what the process callback is for, and a
stop without drain or `pwf_filter_port_unlink()` works in the error callback.
To link a port somewhere else after its source is lost, leave the error
callback first and link from your own thread.

## See also

- [Streams](streams.md) — single-source capture and audio playback
- [Logging](logging.md) — redirecting the library's diagnostics
