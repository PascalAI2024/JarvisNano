/* SPDX-License-Identifier: Apache-2.0 */
#ifndef JR_BLE_JR_BLE_H
#define JR_BLE_JR_BLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jr_core/security_room.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JR_BLE_PACKET_MAX 200U

/* Wi-Fi boot only. Return unused Bluetooth RAM to the heap. Mutually
 * exclusive with Local mode and the room scan until reset. */
esp_err_t jr_ble_release_for_wifi(void);

/* Start once in local mode, after NVS init. No radio activity before this call.
 * The host synchronizes and advertises asynchronously. Reboot to leave BLE. */
esp_err_t jr_ble_start(void);

/* Security demo boot only: passive discovery, no GATT, advertising or pairing.
 * Start is asynchronous. The snapshot is aggregate-only; stop erases the table. */
esp_err_t jr_ble_room_start(void);
bool jr_ble_room_view(jr_security_room_view_t *out);
void jr_ble_room_stop(void);

/* Physical display only. Format non-negative values as six decimal digits. */
int32_t jr_ble_passkey(void);
bool jr_ble_ready(void);
/* Zero until an authenticated phone subscribes. Never use a connection handle
 * as an identity: a later central can receive the same controller handle. */
uint32_t jr_ble_session(void);
/* ATT MTU including its three-byte value header, 23 before negotiation. */
uint16_t jr_ble_mtu(void);

/* Pull a single CONTROL value, without waiting. Zero means unavailable or
 * insufficient space. Use a JR_BLE_PACKET_MAX buffer to drain all packets. */
size_t jr_ble_receive(uint8_t *out, size_t cap);
size_t jr_ble_receive_for(uint32_t session, uint8_t *out, size_t cap);

/* Single application writer, never call from a NimBLE callback or ISR.
 * Success means STATE was submitted to the stack, not acknowledged by the
 * phone. For any stream pin the session before capture and use send_for
 * throughout. Stop on an error, never replay to a new session. */
esp_err_t jr_ble_send(const uint8_t *data, size_t len);
esp_err_t jr_ble_send_for(uint32_t session, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
#endif
