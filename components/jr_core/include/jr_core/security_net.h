/* SPDX-License-Identifier: Apache-2.0 */
#ifndef JR_CORE_SECURITY_NET_H
#define JR_CORE_SECURITY_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JR_SECURITY_NET_TEXT_CAP 33U
#define JR_SECURITY_HTTP_UA_CAP 384U
#define JR_SECURITY_HTTP_LANG_CAP 128U

typedef struct {
    char hostname[JR_SECURITY_NET_TEXT_CAP];
    char vendor_class[JR_SECURITY_NET_TEXT_CAP];
} jr_security_dhcp_facts_t;

/* One BOOTP request, including its cookie and complete options up to END.
 * Other fields and option overload are ignored. Output is empty on failure. */
bool jr_security_dhcp_facts(const uint8_t *packet, size_t len, jr_security_dhcp_facts_t *out);

typedef struct {
    const char *system;
    const char *browser;
    char language[JR_SECURITY_NET_TEXT_CAP];
} jr_security_http_facts_t;

/* HTTP framing is handled by esp_http_server. Project only two bounded
 * header values; no raw user agent or header line survives this function. */
jr_security_http_facts_t jr_security_http_facts(const char *ua, size_t ua_len,
                                               const char *lang, size_t lang_len);
bool jr_security_http_page_target(const char *uri, const char *host, const char *ap_host);
const char *jr_security_http_page(void);

typedef struct {
    uint32_t started_ms;
    uint32_t active_ms;
} jr_security_wifi_lifetime_t;

/* Initialize both timestamps at session start. Activity is a touch, join or
 * first page open. The maximum lifetime takes priority over fresh activity. */
bool jr_security_wifi_expired(jr_security_wifi_lifetime_t *session, uint32_t now,
                              uint32_t idle_ms, uint32_t max_ms, bool activity);

#endif
