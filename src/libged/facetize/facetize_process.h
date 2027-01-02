/*              F A C E T I Z E _ P R O C E S S . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#ifndef LIBGED_FACETIZE_PROCESS_H
#define LIBGED_FACETIZE_PROCESS_H

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

#include "bu/defines.h"

#include "./worker.h"

struct bu_process;
struct _ged_facetize_state;

extern const size_t FACETIZE_WRITE_PROFILE_MIN_BYTES;

typedef void (*FacetizeFileCopyProgress)(uint64_t bytes_copied, void *data);

void
facetize_process_drain_stdout(struct _ged_facetize_state *state,
	struct bu_process *process, FacetizeWorkerClient &channel,
	FacetizeWorkerStatus *status);

void
facetize_process_drain_stderr(struct _ged_facetize_state *state,
	struct bu_process *process);

/* Read all available output and return whether the process had already exited.
 * When it returns true, status includes everything the process sent. */
bool
facetize_process_update(struct _ged_facetize_state *state,
	struct bu_process *process, FacetizeWorkerClient &channel,
	FacetizeWorkerStatus *status);

int
facetize_process_start(struct bu_process **process, FILE **process_input,
	FacetizeWorkerClient &channel,
	const std::vector<std::string> &command,
	const std::string &result_file, const char *mode);

/* If status is supplied, it receives any messages sent before the process
 * ended. */
int
facetize_process_reap(struct _ged_facetize_state *state,
	struct bu_process **process, FacetizeWorkerClient &channel,
	bool terminate, FacetizeWorkerStatus *status = NULL);

int
facetize_process_stop(struct _ged_facetize_state *state,
	struct bu_process **process, FILE *&process_input,
	FacetizeWorkerClient &channel, bool terminate,
	FacetizeWorkerStatus *status = NULL);

double
facetize_write_timeout_seconds(size_t payload_size,
	double profiled_write_bytes, double profiled_write_usec);

int
facetize_file_copy(const char *source, const char *destination,
	FacetizeFileCopyProgress progress = NULL, void *progress_data = NULL);

#endif /* LIBGED_FACETIZE_PROCESS_H */
