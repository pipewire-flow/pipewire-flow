/* SPDX-License-Identifier: MIT */

#ifndef PWF_REPORT_INTERNAL_H
#define PWF_REPORT_INTERNAL_H

#include <pipewire/pipewire.h>

/* A link can briefly hand over a wrong format or buffers that PipeWire
 * replaces at once, so only what lasts this long is reported. */
#define PWF_REPORT_DELAY_NSEC (500 * SPA_NSEC_PER_MSEC)

/* (Re)starts the one-shot report `timer` of `loop`. */
void pwf_arm_report(struct pw_thread_loop* loop, struct spa_source* timer);

#endif /* PWF_REPORT_INTERNAL_H */
