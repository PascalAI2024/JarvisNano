/* SPDX-License-Identifier: Apache-2.0 */
#ifndef JR_TRANSPORT_WS_RX_H
#define JR_TRANSPORT_WS_RX_H

#include <stdlib.h>
#include <string.h>
#include "jr_transport/gemini_live.h"

/* One payload can span many esp_websocket_client read-buffer events.
 * Only the socket task touches this state until the client has stopped. */
typedef struct {
    char *data;
    size_t total;
    size_t have;
} jr_ws_rx_t;

static inline void jr_ws_rx_reset(jr_ws_rx_t *rx)
{
    free(rx->data);
    *rx = (jr_ws_rx_t){0};
}

/* Return the owned, NUL-terminated payload only once complete. A rejected
 * frame costs one drop, regardless of how many continuation events follow. */
static inline char *jr_ws_rx_accept(jr_ws_rx_t *rx, int total, int offset,
                                    const char *data, int len,
                                    void *(*allocate)(size_t), unsigned *drops)
{
    if (offset == 0 && rx->data != NULL) {
        jr_ws_rx_reset(rx);  /* a new message interrupted an incomplete one */
        ++*drops;
    }
    if (offset != 0 && rx->data == NULL) {
        return NULL;         /* rejected or abandoned payload */
    }
    if (total <= 0 || (size_t)total >= JR_GEMINI_RX_MAX || data == NULL ||
        len <= 0 || offset < 0 || offset > total || len > total - offset ||
        (offset != 0 && (rx->total != (size_t)total || rx->have != (size_t)offset))) {
        jr_ws_rx_reset(rx);
        ++*drops;
        return NULL;
    }
    if (offset == 0) {
        rx->data = allocate((size_t)total + 1U);
        if (rx->data == NULL) {
            ++*drops;
            return NULL;
        }
        rx->total = (size_t)total;
    }
    memcpy(rx->data + offset, data, (size_t)len);
    rx->have += (size_t)len;
    if (rx->have != rx->total) {
        return NULL;
    }
    char *ready = rx->data;
    ready[rx->have] = '\0';
    *rx = (jr_ws_rx_t){0};
    return ready;
}

#endif
