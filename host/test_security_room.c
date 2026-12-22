/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_room.h"
#include "unity.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void standard_appearance_and_company_are_distinct(void)
{
    const uint8_t cases[][4] = {
        {3, 0x19, 0x40, 0x00}, /* phone */
        {3, 0x19, 0xc1, 0x00}, /* sports watch */
        {3, 0x19, 0x41, 0x09}, /* earbud */
        {3, 0x19, 0x43, 0x09}, /* headphones are not earbuds */
        {3, 0xff, 0x4c, 0x00}, /* Apple, not necessarily a phone */
        {3, 0xff, 0x06, 0x00}, /* Microsoft, not necessarily Windows */
        {3, 0xff, 0xe0, 0x00}, /* Google, not necessarily Android */
        {3, 0x16, 0x2c, 0xfe}, /* Google-assigned service data, not necessarily Android */
    };
    const jr_security_kind_t expected[] = {
        JR_SECURITY_PHONE, JR_SECURITY_WATCH, JR_SECURITY_EARBUD, JR_SECURITY_OTHER,
        JR_SECURITY_APPLE, JR_SECURITY_OTHER, JR_SECURITY_OTHER, JR_SECURITY_OTHER,
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jr_security_kind_t kind;
        TEST_ASSERT_TRUE(jr_security_room_classify(cases[i], sizeof cases[i], &kind));
        TEST_ASSERT_EQUAL_INT(expected[i], kind);
    }
}

static void apple_types_require_complete_records(void)
{
    const uint8_t earbud[31] = {30, 0xff, 0x4c, 0, 0x07, 25, 1};
    const uint8_t watch[] = {13, 0xff, 0x4c, 0, 0x22, 1, 0x55, 0x10, 5, 0x4a, 0, 0, 0, 0};
    const uint8_t unknown[] = {6, 0xff, 0x4c, 0, 0x22, 1, 0x55};
    const uint8_t other_nearby[] = {10, 0xff, 0x4c, 0, 0x10, 5, 0x07, 0, 0, 0, 0};
    const uint8_t appearance[] = {6, 0xff, 0x4c, 0, 0x22, 1, 0x55, 3, 0x19, 0x40, 0};
    const uint8_t truncated[] = {4, 0xff, 0x4c, 0, 0x07};
    const uint8_t overlong[] = {6, 0xff, 0x4c, 0, 0x10, 255, 0xaa};
    const uint8_t zero_len[] = {5, 0xff, 0x4c, 0, 0x10, 0};
    jr_security_kind_t kind;
    TEST_ASSERT_TRUE(jr_security_room_classify(earbud, sizeof earbud, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_EARBUD, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(watch, sizeof watch, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_WATCH, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(unknown, sizeof unknown, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(other_nearby, sizeof other_nearby, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(appearance, sizeof appearance, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_PHONE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(truncated, sizeof truncated, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(overlong, sizeof overlong, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(zero_len, sizeof zero_len, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
}

static void opaque_apple_reports_still_count(void)
{
    const uint8_t overflow_zero[21] = {20, 0xff, 0x4c, 0, 1, 0x00};
    const uint8_t overflow_ff[21] = {20, 0xff, 0x4c, 0, 1, 0xff};
    /* Even a mask that coincidentally looks like TLVs cannot hint at a watch. */
    const uint8_t overflow_tlv[21] = {20, 0xff, 0x4c, 0, 1, 8, [14] = 0x10, 5, 0x0a};
    /* A complete earbud hint followed by a record missing its length. */
    const uint8_t truncated[32] = {31, 0xff, 0x4c, 0, 0x07, 25, 1, [31] = 0x10};
    const uint8_t appearance[] = {3, 0x19, 0xc0, 0};
    uint8_t combined[sizeof truncated + sizeof appearance];
    jr_security_kind_t kind;
    TEST_ASSERT_TRUE(jr_security_room_classify(overflow_zero, sizeof overflow_zero, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(overflow_ff, sizeof overflow_ff, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(overflow_tlv, sizeof overflow_tlv, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_TRUE(jr_security_room_classify(truncated, sizeof truncated, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_APPLE, kind);
    TEST_ASSERT_FALSE(jr_security_room_classify(truncated, sizeof truncated - 1, &kind));
    memcpy(combined, truncated, sizeof truncated);
    memcpy(combined + sizeof truncated, appearance, sizeof appearance);
    TEST_ASSERT_TRUE(jr_security_room_classify(combined, sizeof combined, &kind));
    TEST_ASSERT_EQUAL_INT(JR_SECURITY_WATCH, kind);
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
    jr_security_room_observe(&room, 5, 50, 1, sample, JR_SECURITY_APPLE);
    jr_security_room_view_t out = jr_security_room_view(&room, 29, 50);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_OTHER]);
    TEST_ASSERT_EQUAL_UINT16(1, out.count[JR_SECURITY_PHONE]);
    TEST_ASSERT_EQUAL_UINT16(0, out.count[JR_SECURITY_APPLE]);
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
    RUN_TEST(standard_appearance_and_company_are_distinct);
    RUN_TEST(apple_types_require_complete_records);
    RUN_TEST(opaque_apple_reports_still_count);
    RUN_TEST(names_do_not_influence_counts);
    RUN_TEST(malformed_advertising_is_not_classified);
    RUN_TEST(window_deduplicates_refreshes_and_expires);
    RUN_TEST(full_table_counts_a_lower_bound_and_reuses_expired_slots);
    return UNITY_END();
}
