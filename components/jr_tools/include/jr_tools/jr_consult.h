/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "jr_tools/jr_tools.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call once at boot, before creating the tools worker. Borrows the same
 * immutable, boot-lifetime API-key header used by the voice connection.
 * Missing, empty or multi-header input leaves consults disabled. */
void jr_consult_set_headers(const char *headers);

/* Synchronous, single-use Live session. Call only from the tools worker
 * with a validated question. The worker owns error formatting and job IDs. */
jr_tool_status_t jr_consult_run(const char *question, jr_tool_result_t *out,
                               bool (*cancelled)(void *), void *ctx);

#ifdef __cplusplus
}
#endif
