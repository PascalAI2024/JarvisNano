/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_net.h"
#include "unity.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static size_t make_request(uint8_t *packet, const uint8_t *options, size_t n)
{
    memset(packet, 0, 240);
    packet[0] = 1;
    packet[1] = 1;
    packet[2] = 6;
    const uint8_t cookie[] = {99, 130, 83, 99};
    memcpy(packet + 236, cookie, sizeof cookie);
    memcpy(packet + 240, options, n);
    return 240 + n;
}

static void dhcp_reads_only_explicit_facts(void)
{
    uint8_t packet[300];
    const uint8_t options[] = {0, 53, 1, 1, 12, 4, 'D', 'E', 'M', 'O',
                               60, 3, 'L', 'A', 'B', 255, 12, 1, 'X'};
    const size_t n = make_request(packet, options, sizeof options);
    jr_security_dhcp_facts_t facts;
    TEST_ASSERT_TRUE(jr_security_dhcp_facts(packet, n, &facts));
    TEST_ASSERT_EQUAL_STRING("DEMO", facts.hostname);
    TEST_ASSERT_EQUAL_STRING("LAB", facts.vendor_class);
    const uint8_t no_facts[] = {53, 1, 3, 255};
    TEST_ASSERT_TRUE(jr_security_dhcp_facts(packet, make_request(packet, no_facts, sizeof no_facts), &facts));
    TEST_ASSERT_EQUAL_STRING("", facts.hostname);
    TEST_ASSERT_EQUAL_STRING("", facts.vendor_class);
}

static void dhcp_refuses_short_duplicate_and_invalid_requests(void)
{
    uint8_t packet[247];
    const uint8_t complete[] = {12, 4, 'D', 'E', 'M', 'O', 255};
    const size_t n = make_request(packet, complete, sizeof complete);
    jr_security_dhcp_facts_t facts;
    for (size_t i = 0; i < n; ++i) {
        TEST_ASSERT_FALSE(jr_security_dhcp_facts(packet, i, &facts));
        TEST_ASSERT_EQUAL_STRING("", facts.hostname);
    }
    packet[241] = 255;
    TEST_ASSERT_FALSE(jr_security_dhcp_facts(packet, n, &facts));
    packet[236] = 0;
    TEST_ASSERT_FALSE(jr_security_dhcp_facts(packet, n, &facts));
    const uint8_t duplicate[] = {12, 1, 'A', 12, 1, 'B', 255};
    TEST_ASSERT_FALSE(jr_security_dhcp_facts(packet, make_request(packet, duplicate, sizeof duplicate), &facts));
    const uint8_t empty[] = {60, 0, 255};
    TEST_ASSERT_FALSE(jr_security_dhcp_facts(packet, make_request(packet, empty, sizeof empty), &facts));
}

static void dhcp_bounds_and_filters_text(void)
{
    uint8_t packet[500], options[260] = {12, 255};
    memset(options + 2, 'Z', 255);
    options[257] = 255;
    size_t n = make_request(packet, options, 258);
    jr_security_dhcp_facts_t facts;
    TEST_ASSERT_TRUE(jr_security_dhcp_facts(packet, n, &facts));
    TEST_ASSERT_EQUAL_UINT(JR_SECURITY_NET_TEXT_CAP - 1, strlen(facts.hostname));
    TEST_ASSERT_EQUAL_CHAR('.', facts.hostname[JR_SECURITY_NET_TEXT_CAP - 2]);
    options[256] = 0xff; /* invalid byte beyond the display cap */
    n = make_request(packet, options, 258);
    TEST_ASSERT_TRUE(jr_security_dhcp_facts(packet, n, &facts));
    TEST_ASSERT_EQUAL_STRING("", facts.hostname);
    const uint8_t control[] = {60, 3, 'A', 0, 'B', 255};
    TEST_ASSERT_TRUE(jr_security_dhcp_facts(packet, make_request(packet, control, sizeof control), &facts));
    TEST_ASSERT_EQUAL_STRING("", facts.vendor_class);
}

static void http_facts_use_bounded_non_nul_terminated_values(void)
{
    const char ua[] = {'A','n','d','r','o','i','d',' ','C','h','r','o','m','e','/','1',' ','E','d','g','A','/','1'};
    const char lang[] = {'\t','e','n','-','G','B',',','f','r',';','q','=','0','.','4'};
    jr_security_http_facts_t facts = jr_security_http_facts(ua, sizeof ua, lang, sizeof lang);
    TEST_ASSERT_EQUAL_STRING("Android", facts.system);
    TEST_ASSERT_EQUAL_STRING("Edge", facts.browser);
    TEST_ASSERT_EQUAL_STRING("en-GB", facts.language);
    const char ios[] = "(iPhone) Version/1 Mobile Safari/1";
    facts = jr_security_http_facts(ios, sizeof ios - 1, NULL, 0);
    TEST_ASSERT_EQUAL_STRING("iOS / iPadOS", facts.system);
    TEST_ASSERT_EQUAL_STRING("Safari", facts.browser);
    TEST_ASSERT_EQUAL_STRING("", facts.language);
}

static void http_ignores_truncated_hostile_and_excess_values(void)
{
    const char partial[] = {'C','h','r','o','m','e'};
    const char invalid[] = "Android\r\nWindows";
    char too_long[JR_SECURITY_HTTP_UA_CAP];
    memset(too_long, 'z', sizeof too_long);
    memcpy(too_long, "Linux Firefox/", sizeof "Linux Firefox/" - 1);
    jr_security_http_facts_t facts = jr_security_http_facts(partial, sizeof partial, "en-", 3);
    TEST_ASSERT_NULL(facts.browser);
    TEST_ASSERT_EQUAL_STRING("", facts.language);
    facts = jr_security_http_facts(invalid, sizeof invalid - 1, "en\0-US", 6);
    TEST_ASSERT_NULL(facts.system);
    TEST_ASSERT_EQUAL_STRING("", facts.language);
    facts = jr_security_http_facts(too_long, sizeof too_long, "*", 1);
    TEST_ASSERT_NULL(facts.system);
    TEST_ASSERT_NULL(facts.browser);
    TEST_ASSERT_EQUAL_STRING("", facts.language);
}

static void only_the_local_read_only_page_is_a_demo_target(void)
{
    const char host[] = "192.0.2.1";
    TEST_ASSERT_TRUE(jr_security_http_page_target("/", host, host));
    TEST_ASSERT_FALSE(jr_security_http_page_target("/api/cockpit", host, host));
    TEST_ASSERT_FALSE(jr_security_http_page_target("/?data=fixture", host, host));
    TEST_ASSERT_FALSE(jr_security_http_page_target("/", "198.51.100.1", host));
    TEST_ASSERT_NULL(strstr(jr_security_http_page(), "<input"));
    TEST_ASSERT_NULL(strstr(jr_security_http_page(), "<form"));
    TEST_ASSERT_NULL(strstr(jr_security_http_page(), "<script"));
}

enum { WIFI_IDLE_MS = 300000, WIFI_MAX_MS = 900000 };

static void wifi_exits_without_activity(void)
{
    jr_security_wifi_lifetime_t session = {.started_ms = 1000, .active_ms = 1000};
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, 300999, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, 301000, WIFI_IDLE_MS, WIFI_MAX_MS, false));
}

static void wifi_late_join_restarts_idle(void)
{
    jr_security_wifi_lifetime_t session = {0};
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, WIFI_IDLE_MS - 1, WIFI_IDLE_MS, WIFI_MAX_MS, true));
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, 2 * WIFI_IDLE_MS - 2, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, 2 * WIFI_IDLE_MS - 1, WIFI_IDLE_MS, WIFI_MAX_MS, false));
}

static void wifi_first_page_open_restarts_idle(void)
{
    jr_security_wifi_lifetime_t session = {0};
    /* Associate, then open the page just before the renewed deadline. */
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, 250000, WIFI_IDLE_MS, WIFI_MAX_MS, true));
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, 549999, WIFI_IDLE_MS, WIFI_MAX_MS, true));
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, 849998, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, 849999, WIFI_IDLE_MS, WIFI_MAX_MS, false));
}

static void wifi_rejoins_cannot_reset_session_cap(void)
{
    jr_security_wifi_lifetime_t session = {0};
    for (uint32_t t = 60000; t < WIFI_MAX_MS; t += 60000) {
        TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, t, WIFI_IDLE_MS, WIFI_MAX_MS, true));
    }
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, WIFI_MAX_MS, WIFI_IDLE_MS, WIFI_MAX_MS, true));
}

static void wifi_deadlines_survive_clock_wrap(void)
{
    const uint32_t start = UINT32_MAX - 1000;
    jr_security_wifi_lifetime_t session = {.started_ms = start, .active_ms = start};
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, start + 999, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, start + WIFI_IDLE_MS - 10, WIFI_IDLE_MS, WIFI_MAX_MS, true));
    TEST_ASSERT_FALSE(jr_security_wifi_expired(&session, start + 2 * WIFI_IDLE_MS - 11, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, start + 2 * WIFI_IDLE_MS - 10, WIFI_IDLE_MS, WIFI_MAX_MS, false));
    TEST_ASSERT_TRUE(jr_security_wifi_expired(&session, start + WIFI_MAX_MS, WIFI_IDLE_MS, WIFI_MAX_MS, true));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(dhcp_reads_only_explicit_facts);
    RUN_TEST(dhcp_refuses_short_duplicate_and_invalid_requests);
    RUN_TEST(dhcp_bounds_and_filters_text);
    RUN_TEST(http_facts_use_bounded_non_nul_terminated_values);
    RUN_TEST(http_ignores_truncated_hostile_and_excess_values);
    RUN_TEST(only_the_local_read_only_page_is_a_demo_target);
    RUN_TEST(wifi_exits_without_activity);
    RUN_TEST(wifi_late_join_restarts_idle);
    RUN_TEST(wifi_first_page_open_restarts_idle);
    RUN_TEST(wifi_rejoins_cannot_reset_session_cap);
    RUN_TEST(wifi_deadlines_survive_clock_wrap);
    return UNITY_END();
}
