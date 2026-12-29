/* SPDX-License-Identifier: MIT */

#include "pwf_report_internal.h"

void pwf_arm_report(struct pw_thread_loop* loop, struct spa_source* timer)
{
    struct timespec delay = { .tv_sec = 0, .tv_nsec = PWF_REPORT_DELAY_NSEC };
    pw_loop_update_timer(pw_thread_loop_get_loop(loop), timer, &delay, NULL, false);
}
