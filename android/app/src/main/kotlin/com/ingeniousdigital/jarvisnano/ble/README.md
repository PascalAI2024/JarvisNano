# Nano Bluetooth link

See [Android setup](../../../../../../../../README.md) to enter the one-boot Bluetooth mode and try a shortcut. The firmware endpoints are [jr_ble](../../../../../../../../../components/jr_ble/src/jr_ble.c) and [phone.c](../../../../../../../../../main/phone.c).

## Session

Android acts as the GATT central. **Connect** starts a 12-second scan for the service UUID. The client ignores local names and selects the first connectable match. Setup has a 60-second deadline. Enter the new PIN shown by the intended Nano in the Android system dialog. Cancel if that Nano shows no PIN.

Nano allows one connection, uses LE Secure Connections with authenticated passkey entry and requires a 16-byte encryption key. Nano stores no bond. The app does not read the passkey. Each new session starts with serving off.

| Attribute | UUID | Purpose |
| --- | --- | --- |
| Service | `1ec185cd-4bc7-5797-a8b1-0f5b66c59757` | Nano service |
| State | `dab5c3d4-915d-5f25-acc9-9d511df742bf` | Nano notifications |
| Control | `2e14c0f2-4b07-5802-a8f9-369752d7cf2a` | Phone writes with response |

The client requests ATT MTU 247 and limits each packet to `min(200, negotiated MTU − 3)` bytes. The State subscription and an authenticated `H` notification must both complete before application traffic. The client can request another hello with `?` on Control. A successful ATT response confirms transport only.

## Packets

Each row is one notification or write. Opcodes are single ASCII bytes. All 16-bit fields are little-endian. No newline or NUL terminator is sent.

| Direction | Packet | Meaning |
|---|---|---|
| Phone → Nano | `?` | Request hello |
| Nano → phone | `H` | Authenticated hello |
| Phone → Nano | `R` + one binary byte | 0 stops serving, 1 enables the tap shortcut, 3 requests shortcut and held-to-talk. Voice alone (2) is unsupported. |
| Nano → phone | `Q` | Run the phone’s configured shortcut |
| Phone → Nano | `M<text>` | 1–48 printable ASCII characters, displayed for 20 s |
| Phone → Nano | `E<id> <caption>` | Firmware expression ID, mandatory space and 0–32 printable ASCII characters, displayed for 6.5 s |
| Nano → phone | `B` + count (u16) | Begin a clip and replace any incomplete clip |
| Nano → phone | `A` + audio block | 134 bytes including opcode |
| Nano → phone | `P` + token (u16) | Poll the decoder after a window of blocks |
| Phone → Nano | `K` + token (u16) + cursor (u16) | Echo the token and report the first missing block, or the count if complete |
| Nano → phone | `Z` | End a complete clip |

## Audio and recovery

The phone requests voice only with the speech pack installed and space for 134 bytes per notification (MTU ≥ 137). Nano also requires working audio. Only a physical BOOT hold starts capture. Nano mutes before sending. Session loss, a face-down orientation or missing or stale sensor data aborts capture or transfer.

The [encoder](../../../../../../../../../components/jr_dsp/include/jr_dsp/phone_audio.h) emits 256 mono samples at 16 kHz per block (16 ms). After `A` come the zero-based sequence number (u16), first PCM sample (s16), IMA ADPCM step index (u8, 0–88) and 128 bytes encoding 255 more samples, low nibble first. The final high nibble is zero. Nano sends 12–500 blocks. [PhoneTransfer](PhoneAudio.kt) accepts counts from 2 to 500 and decodes only the contiguous prefix.

Nano polls after at most 24 blocks and resumes from the acknowledged cursor. It allows three 700 ms polls per window, rejects cursors outside the window and aborts after three consecutive acknowledgements without progress. The transfer budget is 18 seconds. Android discards an unfinished clip after 20 seconds. Only a complete `Z` releases PCM16LE to local transcription.

A disconnect, write timeout or overflow of the 512-packet notification queue tears down the link. [BleWire.kt](BleWire.kt) scopes queued data to one session. [LocalViewModel](../ui/screens/LocalViewModel.kt) clears partial recordings, cancels work for a lost session and requires a fresh **Serve Nano**. No clip is automatically retried on another connection.
