/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/security_room.h"

#include <string.h>

/* Bluetooth SIG Assigned Numbers, Common Data Types and Appearance Values. */
enum {
    AD_APPEARANCE = 0x19,
    APPEARANCE_CATEGORY = 0xffc0,
    APPEARANCE_PHONE = 0x0040,
    APPEARANCE_WATCH = 0x00c0,
    APPEARANCE_EARBUD = 0x0941,
};

bool jr_security_room_classify(const uint8_t *data, size_t len, jr_security_kind_t *kind)
{
    *kind = JR_SECURITY_OTHER;
    jr_security_kind_t parsed = JR_SECURITY_OTHER;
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
            uint16_t value = (uint16_t)data[1] | (uint16_t)data[2] << 8;
            if ((value & APPEARANCE_CATEGORY) == APPEARANCE_PHONE) parsed = JR_SECURITY_PHONE;
            else if ((value & APPEARANCE_CATEGORY) == APPEARANCE_WATCH) parsed = JR_SECURITY_WATCH;
            else if (value == APPEARANCE_EARBUD) parsed = JR_SECURITY_EARBUD;
        }
        data += size;
        len -= size;
    }
    *kind = parsed;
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
            if (kind != JR_SECURITY_OTHER) entry->kind = kind;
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
