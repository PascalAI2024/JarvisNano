/* SPDX-License-Identifier: Apache-2.0 */
#ifndef JR_CORE_SECURITY_ROOM_H
#define JR_CORE_SECURITY_ROOM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JR_SECURITY_ROOM_CAP 120U

typedef enum {
    JR_SECURITY_OTHER,
    JR_SECURITY_PHONE,
    JR_SECURITY_EARBUD,
    JR_SECURITY_WATCH,
    JR_SECURITY_APPLE,
    JR_SECURITY_KIND_COUNT,
} jr_security_kind_t;

/* The only room data the display receives. There are no per-device fields. */
typedef struct {
    uint16_t count[JR_SECURITY_KIND_COUNT];
    bool limited; /* at least one advertiser did not fit in the current window */
} jr_security_room_view_t;

typedef struct {
    uint32_t last_ms;
    uint8_t address[6];
    uint8_t address_type;
    uint8_t kind;
    bool occupied;
} jr_security_room_entry_t;

typedef struct {
    jr_security_room_entry_t entries[JR_SECURITY_ROOM_CAP];
    uint32_t dropped_ms;
    bool dropped;
} jr_security_room_t;

/* Classify Appearance or a recognized Apple manufacturer record. Only the
 * category survives: no name, model, battery, identifier or activity state.
 * Unrecognized Apple payloads stay APPLE. Return false on invalid outer
 * AD framing; unidentified reports count as OTHER. */
bool jr_security_room_classify(const uint8_t *data, size_t len, jr_security_kind_t *kind);

/* A zeroed table is empty. Calls use one monotonically advancing modular
 * clock and a constant nonzero window_ms shorter than half its period. */
void jr_security_room_observe(jr_security_room_t *room, uint32_t now, uint32_t window_ms,
                              uint8_t address_type, const uint8_t address[6], jr_security_kind_t kind);
jr_security_room_view_t jr_security_room_view(jr_security_room_t *room, uint32_t now, uint32_t window_ms);

#endif
