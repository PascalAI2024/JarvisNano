package com.ingeniousdigital.jarvisnano.ble

import java.util.UUID

/** Canonical GATT service. A device name is never evidence of a Nano. */
object BleConstants {
    val SERVICE_UUID: UUID = UUID.fromString("1ec185cd-4bc7-5797-a8b1-0f5b66c59757")
    val CHAR_STATE: UUID = UUID.fromString("dab5c3d4-915d-5f25-acc9-9d511df742bf")
    val CHAR_CONTROL: UUID = UUID.fromString("2e14c0f2-4b07-5802-a8f9-369752d7cf2a")
    val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805F9B34FB")
}
