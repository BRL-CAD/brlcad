/*                     D A T E T I M E . H
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#ifndef BU_DATETIME_H
#define BU_DATETIME_H

#include "common.h"

#include <stddef.h> /* for size_t */
#include <stdlib.h> /* for getenv */

#include "bu/defines.h"
#include "bu/vls.h"

__BEGIN_DECLS

/** @addtogroup bu_datetime
 * @brief
 * Cross platform wrapper for timing functionality.
 */
/** @{ */
/** @file bu/datetime.h */

/**
 * Returns the current Unix-epoch wall-clock timestamp in microseconds.
 *
 * This is not a monotonic clock: system time corrections can cause
 * successive values to move backwards.
 *
 * Example use:
 * @code
 * int64_t start = bu_gettime();
 * do_some_work_here();
 * double elapsed = bu_gettime() - start;
 * double seconds = elapsed / 1000000.0;
 * printf("time: %.2f\n", seconds);
 * @endcode
 *
 * @return The current Unix-epoch timestamp, or -1 if the clock is
 * unavailable or its query fails.
 */
BU_EXPORT extern int64_t bu_gettime(void);

/**
 * Returns the accumulated CPU (user+system) time counter for the current
 * process, in nanoseconds.
 *
 * Unlike bu_gettime(), this value is not a wall-clock or epoch timestamp.  It
 * measures CPU time consumed by the process across all threads.  Its resolution
 * depends on the platform.  Returns -1 if the timer is unavailable or its query
 * fails.
 */
BU_EXPORT extern int64_t bu_timer_cpu(void);

/**
 * Returns the accumulated CPU (user+system) time counter for the current
 * thread, in nanoseconds.
 *
 * This is useful for profiling small regions of threaded work without charging
 * scheduler preemption or other threads' work to the measured interval.  Its
 * resolution depends on the platform.  Returns -1 if the timer is unavailable
 * or its query fails.
 */
BU_EXPORT extern int64_t bu_timer_cpu_thread(void);

/**
 * Evaluate a Unix-epoch seconds input as UTC time in ISO-8601 format.
 *
 * The function replaces the contents of an initialized \p utc_result.  A NULL
 * output pointer produces no output.  If \p time_val is outside the date
 * formatter's supported range or conversion otherwise fails, the function
 * writes "0000-00-00T00:00:00Z".
 */
BU_EXPORT void bu_utctime(struct bu_vls *utc_result, const int64_t time_val);

/** @} */

__END_DECLS

#endif  /* BU_DATETIME_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
