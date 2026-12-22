/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_room.h"
#include "unity.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void standard_appearance_only(void)
{
    const uint8_t cases[][4] = {
        {3, 0x19, 0x40, 0x00}, /* phone */
        {3, 0x19, 0xc1, 0x00}, /* sports watch */
        {3, 0x19, 0x41, 0x09}, /* earbud */
        {3, 0x19, 0x43, 0x09}, /* headphones are not earbuds */
        {3, 0xff, 0x4c, 0x00}, /* company ID does not identify a type */
    };
    const jr_security_kind_t expected[] = {
        JR_SECURITY_PHONE, JR_SECURITY_WATCH, JR_SECURITY_EARBUD, JR_SECURITY_OTHER, JR_SECURITY_OTHER,
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jr_security_kind_t kind;
        TEST_ASSERT_TRUE(jr_security_room_classify(cases[i], sizeof cases[i], &kind));
        TEST_ASSERT_EQUAL_INT(expected[i], kind);
    }
}

static void names_do_not_influence_counts(void)
{
    uint8_t packet[260];
    memset(packet, 0xff, sizeof packet);
    packet[1] = 0x09; /* a complete local name, overlong and not UTF-8 */
    const uint8_t tail[] = {3, 0x19, 0x40, 0};
    memcpy(packet + 256, tail, sizeof tail);
    jr_security_kind_t kind;
    TEST_ASSERT_TRUE(jr_security_room_classify(packet, sizeof packet, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_PHONE, kind);
    const uint8_t name[] = {6, 0x09, 'W', 'a', 't', 'c', 'h'};
    TEST_ASSERT_TRUE(jr_security_room_classify(name, sizeof name, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_OTHER, kind);
}

static void malformed_advertising_is_not_classified(void)
{
    const uint8_t good[] = {3, 0x19, 0x40, 0, 0, 0};
    jr_security_kind_t kind;
    for (size_t size = 1; size < 4; ++size) {
        TEST_ASSERT_FALSE(jr_security_room_classify(good, size, &kind));
        TEST_ASSERT_EQUAL_INT(JR_SECURITY_OTHER, kind);
    }
    TEST_ASSERT_TRUE(jr_security_room_classify(good, sizeof good, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_PHONE, kind);
    const uint8_t bad_tail[] = {3, 0x19, 0x40, 0, 5, 0x09};
    const uint8_t bad_appearance[] = {2, 0x19, 0x40};
    const uint8_t bad_padding[] = {0, 3, 0x19, 0x40, 0};
    const uint8_t duplicate[] = {3, 0x19, 0x40, 0, 3, 0x19, 0xc0, 0};
    TEST_ASSERT_FALSE(jr_security_room_classify(bad_tail, sizeof bad_tail, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_OTHER, kind);
    TEST_ASSERT_FALSE(jr_security_room_classify(bad_appearance, sizeof bad_appearance, &kind));
    TEST_ASSERT_FALSE(jr_security_room_classify(bad_padding, sizeof bad_padding, &kind));
    TEST_ASSERT_FALSE(jr_security_room_classify(duplicate, sizeof duplicate, &kind));
    TEST_ASSERT_TRUE(jr_security_room_classify(NULL, 0, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_OTHER, kind);
}

static void window_deduplicates_refreshes_and_expires(void)
{
    jr_security_room_t room = {0};
    const uint8_t sample[] = {1, 0, 0, 0, 0, 0xc0};
    jr_security_room_observe(&room, UINT32_MAX - 20, 50, 1, sample, JR_SECURITY_PHONE);
    jr_security_room_observe(&room, UINT32_MAX - 19, 50, 0, sample, JR_SECURITY_OTHER);
    jr_security_room_observe(&room, 5, 50, 1, sample, JR_SECURITY_OTHER);
    jr_security_room_view_t out = jr_security_room_view(&room, 29, 50);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_OTHER]);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_PHONE]);
    out = jr_security_room_view(&room, 30, 50);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_OTHER]);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_PHONE]);
    out = jr_security_room_view(&room, 55, 50);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_PHONE]);
    TEST_ASSERT_EQUAL_MEMORY((jr_security_room_entry_t[2]){{0}}, room.entries,
                             2 * sizeof room.entries[0]);
}

static void full_table_counts_a_lower_bound_and_reuses_expired_slots(void)
{
    jr_security_room_t room = {0};
    uint8_t sample[6] = {0};
    for (unsigned i = 0; i < JR_SECURITY_ROOM_CAP; ++i) {
        sample[0] = (uint8_t)i;
        jr_security_room_observe(&room, 100, 50, 1, sample, JR_SECURITY_OTHER);
    }
    jr_security_room_observe(&room, 110, 50, 1, sample, JR_SECURITY_PHONE);
    jr_security_room_view_t out = jr_security_room_view(&room, 110, 50);
    TEST_ASSERT_FALSE(out.limited);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_PHONE]);
    jr_security_room_observe(&room, 111, 50, 0, sample, JR_SECURITY_WATCH);
    out = jr_security_room_view(&room, 111, 50);
    TEST_ASSERT_TRUE(out.limited);
    TEST_ASSERT_EQUAL_UINT16(JR_SECURITY_ROOM_CAP - 1, out.count[JR_SECURITY_OTHER]);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_WATCH]);
    jr_security_room_observe(&room, 150, 50, 0, sample, JR_SECURITY_WATCH);
    out = jr_security_room_view(&room, 150, 50);
    TEST_ASSERT_TRUE(out.limited);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_OTHER]);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_WATCH]);
    out = jr_security_room_view(&room, 161, 50);
    TEST_ASSERT_FALSE(out.limited);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_PHONE]);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_WATCH]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(standard_appearance_only);
    RUN_TEST(names_do_not_influence_counts);
    RUN_TEST(malformed_advertising_is_not_classified);
    RUN_TEST(window_deduplicates_refreshes_and_expires);
    RUN_TEST(full_table_counts_a_lower_bound_and_reuses_expired_slots);
    return UNITY_END();
}
