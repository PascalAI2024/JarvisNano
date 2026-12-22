/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_net.h"

#include <string.h>

static bool alpha(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static bool text_byte(unsigned char c)
{
    return c >= ' ' && c <= '~';
}

static void option_text(char dst[JR_SECURITY_NET_TEXT_CAP], const uint8_t *src,
                        size_t len, bool hostname)
{
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = src[i];
        if (hostname ? !(alpha(c) || digit(c) || c == '-' || c == '.' || c == '_') : !text_byte(c)) return;
    }
    const size_t cap = JR_SECURITY_NET_TEXT_CAP - 1;
    const size_t size = len > cap ? cap : len;
    memcpy(dst, src, size);
    if (len > cap) dst[cap - 1] = '.';
}

bool jr_security_dhcp_facts(const uint8_t *packet, size_t len, jr_security_dhcp_facts_t *out)
{
    enum { BOOTP_FIXED = 236, PAD = 0, HOSTNAME = 12, VENDOR_CLASS = 60, END = 255 };
    static const uint8_t cookie[] = {99, 130, 83, 99};
    *out = (jr_security_dhcp_facts_t){0};
    const size_t options = BOOTP_FIXED + sizeof cookie;
    if (len <= options || packet[0] != 1 || packet[1] != 1 || packet[2] != 6 ||
        memcmp(packet + BOOTP_FIXED, cookie, sizeof cookie)) return false;
    const uint8_t *name = NULL, *vendor = NULL;
    size_t name_len = 0, vendor_len = 0;
    for (size_t i = options; i < len;) {
        const uint8_t id = packet[i++];
        if (id == PAD) continue;
        if (id == END) {
            if (name) option_text(out->hostname, name, name_len, true);
            if (vendor) option_text(out->vendor_class, vendor, vendor_len, false);
            return true;
        }
        if (i == len) return false;
        const uint8_t size = packet[i++];
        if (size > len - i) return false;
        if (id == HOSTNAME) {
            if (name || !size) return false;
            name = packet + i;
            name_len = size;
        } else if (id == VENDOR_CLASS) {
            if (vendor || !size) return false;
            vendor = packet + i;
            vendor_len = size;
        }
        i += size;
    }
    return false;
}

static bool field_value(const char *s, size_t n, size_t cap)
{
    if (!s || !n || n >= cap) return false;
    for (size_t i = 0; i < n; ++i) if (!text_byte(s[i]) && s[i] != '\t') return false;
    return true;
}

static bool has(const char *s, size_t n, const char *needle)
{
    const size_t m = strlen(needle);
    if (m > n) return false;
    for (size_t i = 0; i <= n - m; ++i) if (!memcmp(s + i, needle, m)) return true;
    return false;
}

static bool ows(char c)
{
    return c == ' ' || c == '\t';
}

/* Report the first tag, not a guessed system locale. Wildcard and malformed
 * tags do not name a language. Trailing negotiation weights are not shown. */
static void language_tag(char dst[JR_SECURITY_NET_TEXT_CAP], const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && ows(s[i])) ++i;
    const size_t start = i;
    size_t subtag = 0;
    bool primary = true;
    while (i < n && s[i] != ',' && s[i] != ';' && !ows(s[i])) {
        const char c = s[i++];
        if (c == '-') {
            if (!subtag) return;
            primary = false;
            subtag = 0;
        } else if ((!alpha(c) && (primary || !digit(c))) || ++subtag > 8) return;
    }
    if (!subtag || i - start >= JR_SECURITY_NET_TEXT_CAP) return;
    const size_t end = i;
    while (i < n && ows(s[i])) ++i;
    if (i < n && s[i] != ',' && s[i] != ';') return;
    memcpy(dst, s + start, end - start);
}

jr_security_http_facts_t jr_security_http_facts(const char *ua, size_t ua_len,
                                               const char *lang, size_t lang_len)
{
    jr_security_http_facts_t out = {0};
    if (field_value(ua, ua_len, JR_SECURITY_HTTP_UA_CAP)) {
        if (has(ua, ua_len, "Android")) out.system = "Android";
        else if (has(ua, ua_len, "iPhone") || has(ua, ua_len, "iPad")) out.system = "iOS / iPadOS";
        else if (has(ua, ua_len, "Windows")) out.system = "Windows";
        else if (has(ua, ua_len, "CrOS")) out.system = "ChromeOS";
        else if (has(ua, ua_len, "Macintosh")) out.system = "macOS";
        else if (has(ua, ua_len, "Linux")) out.system = "Linux";
        if (has(ua, ua_len, "Edg/") || has(ua, ua_len, "EdgA/") || has(ua, ua_len, "EdgiOS/")) out.browser = "Edge";
        else if (has(ua, ua_len, "OPR/") || has(ua, ua_len, "OPiOS/")) out.browser = "Opera";
        else if (has(ua, ua_len, "SamsungBrowser/")) out.browser = "Samsung Internet";
        else if (has(ua, ua_len, "Firefox/") || has(ua, ua_len, "FxiOS/")) out.browser = "Firefox";
        else if (has(ua, ua_len, "Chrome/") || has(ua, ua_len, "CriOS/")) out.browser = "Chrome";
        else if (has(ua, ua_len, "Version/") && has(ua, ua_len, "Safari/")) out.browser = "Safari";
    }
    if (field_value(lang, lang_len, JR_SECURITY_HTTP_LANG_CAP)) language_tag(out.language, lang, lang_len);
    return out;
}

bool jr_security_http_page_target(const char *uri, const char *host, const char *ap_host)
{
    return !strcmp(uri, "/") && !strcmp(host, ap_host);
}

const char *jr_security_http_page(void)
{
    return "<!doctype html><html lang=en><meta charset=utf-8>"
           "<meta name=viewport content=\"width=device-width, initial-scale=1\">"
           "<title>Jarvis Security Demo</title><h1>Jarvis Security Demo</h1>"
           "<p>This is a local demonstration, not an internet connection.</p>"
           "<p>Look at the Nano to see the network and browser details your device sent. "
           "Nothing is saved. Disconnect from the demo Wi-Fi when you are done.</p></html>";
}

bool jr_security_wifi_expired(jr_security_wifi_lifetime_t *session, uint32_t now,
                              uint32_t idle_ms, uint32_t max_ms, bool activity)
{
    if (now - session->started_ms >= max_ms) return true;
    if (activity) session->active_ms = now;
    return now - session->active_ms >= idle_ms;
}
