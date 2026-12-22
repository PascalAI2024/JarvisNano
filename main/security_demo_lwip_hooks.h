/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>

void security_demo_dhcp_observe(const void *packet, size_t length);

/* IDF 5.5.6 handle_dhcp: the hook's second argument is allocation size, not
 * received size. Use tlen from the same scope to reject truncated datagrams.
 * Leave the stock server's decision and reply untouched. */
#define LWIP_HOOK_DHCPS_POST_STATE(msg, allocated, state) \
    (((state) == DHCPS_STATE_OFFER || (state) == DHCPS_STATE_ACK) \
        ? security_demo_dhcp_observe((msg), tlen) : (void)0, (state))
