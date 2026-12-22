/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_room.h"

#include <string.h>

/* Bluetooth SIG Assigned Numbers: Common Data Types, Appearance Values and
 * Company Identifiers. The Apple record shapes are historic observations. */
enum {
    AD_APPEARANCE = 0x19,
    AD_MANUFACTURER = 0xff,
    COMPANY_APPLE = 0x004c,
    APPEARANCE_CATEGORY = 0xffc0,
    APPEARANCE_PHONE = 0x0040,
    APPEARANCE_WATCH = 0x00c0,
    APPEARANCE_EARBUD = 0x0941,
};

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static jr_security_kind_t apple_kind(const uint8_t *p, size_t len)
{
    /* The 16-byte background overflow mask is opaque, not a TLV list. */
    if (len == 17 && p[0] == 0x01U) return JR_SECURITY_APPLE;
    jr_security_kind_t hint = JR_SECURITY_APPLE;
    while (len) {
        if (len < 2) return JR_SECURITY_APPLE;
        const uint8_t type = p[0], size = p[1];
        p += 2;
        len -= 2;
        if (!size || size > len) return JR_SECURITY_APPLE;
        if (type == 0x07 && size == 25 && p[0] == 0x01) {
            hint = JR_SECURITY_EARBUD;
        } else if (type == 0x10 && size == 5 && (p[0] & 0x0fU) == 0x0aU && hint != JR_SECURITY_EARBUD) {
            /* Only recognize the watch discriminator. No other status or
             * activity is interpreted, and no tag or suffix is read. */
            hint = JR_SECURITY_WATCH;
        }
        p += size;
        len -= size;
    }
    return hint;
}

bool jr_security_room_classify(const uint8_t *data, size_t len, jr_security_kind_t *kind)
{
    *kind = JR_SECURITY_OTHER;
    jr_security_kind_t appearance = JR_SECURITY_OTHER, manufacturer = JR_SECURITY_OTHER;
    bool seen = false;
    while (len) {
        const uint8_t size = *data++;
        --len;
        if (!size) {
            /* Zero terminates the sequence. Only zero padding may follow. */
            while (len) {
                if (*data++) return false;
                --len;
            }
            break;
        }
        if (size > len) return false;
        if (data[0] == AD_APPEARANCE) {
            if (size != 3 || seen) return false;
            seen = true;
            const uint16_t value = le16(data + 1);
            if ((value & APPEARANCE_CATEGORY) == APPEARANCE_PHONE) appearance = JR_SECURITY_PHONE;
            else if ((value & APPEARANCE_CATEGORY) == APPEARANCE_WATCH) appearance = JR_SECURITY_WATCH;
            else if (value == APPEARANCE_EARBUD) appearance = JR_SECURITY_EARBUD;
        } else if (data[0] == AD_MANUFACTURER) {
            if (size < 3) return false;
            if (le16(data + 1) == COMPANY_APPLE) {
                const jr_security_kind_t hint = apple_kind(data + 3, size - 3U);
                if (manufacturer == JR_SECURITY_OTHER || hint == JR_SECURITY_EARBUD ||
                    (manufacturer == JR_SECURITY_APPLE && hint == JR_SECURITY_WATCH)) manufacturer = hint;
            }
        }
        data += size;
        len -= size;
    }
    *kind = appearance != JR_SECURITY_OTHER ? appearance : manufacturer;
    return true;
}

static bool expired(const jr_security_room_entry_t *entry, uint32_t now, uint32_t window_ms)
{
    return now - entry->last_ms >= window_ms;
}

void jr_security_room_observe(jr_security_room_t *room, uint32_t now, uint32_t window_ms,
                              uint8_t address_type, const uint8_t address[6], jr_security_kind_t kind)
{
    jr_security_room_entry_t *slot = NULL;
    for (size_t i = 0; i < JR_SECURITY_ROOM_CAP; ++i) {
        jr_security_room_entry_t *entry = &room->entries[i];
        if (!entry->occupied || expired(entry, now, window_ms)) {
            if (!slot) slot = entry;
        } else if (entry->address_type == address_type && !memcmp(entry->address, address, 6)) {
            entry->last_ms = now;
            if (kind != JR_SECURITY_OTHER &&
                (kind != JR_SECURITY_APPLE || entry->kind == JR_SECURITY_OTHER)) entry->kind = kind;
            return;
        }
    }
    if (!slot) {
        room->dropped = true;
        room->dropped_ms = now;
        return;
    }
    slot->last_ms = now;
    memcpy(slot->address, address, sizeof slot->address);
    slot->address_type = address_type;
    slot->kind = kind;
    slot->occupied = true;
}

jr_security_room_view_t jr_security_room_view(jr_security_room_t *room, uint32_t now, uint32_t window_ms)
{
    jr_security_room_view_t out = {0};
    for (size_t i = 0; i < JR_SECURITY_ROOM_CAP; ++i) {
        jr_security_room_entry_t *entry = &room->entries[i];
        if (!entry->occupied) continue;
        if (expired(entry, now, window_ms)) memset(entry, 0, sizeof *entry);
        else ++out.count[entry->kind];
    }
    if (room->dropped && now - room->dropped_ms >= window_ms) room->dropped = false;
    out.limited = room->dropped;
    return out;
}
