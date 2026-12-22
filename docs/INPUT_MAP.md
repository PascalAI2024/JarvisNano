# Input Map

**Companion to [`docs/GLASS_DESIGN.md`](GLASS_DESIGN.md).**
Last reconciled with live firmware (`main/main.c`, `components/jr_hal/src/input_touch.c`, `components/jr_power/src/jr_power.c`, `components/jr_imu/src/jr_imu.c`): **2026-12-12**.

---

## 1. Governing principles

> **Buttons address the DEVICE. Glass addresses the CONVERSATION. Body addresses the SITUATION.**

| Channel | Scope | Why it belongs there |
|---|---|---|
| **Buttons** (`PWR`, `BOOT`) | Device-level escape hatches | Context-free and always available — even when the glass is dark, sleeping, or showing a modal. |
| **Glass** (CST9217 touch) | Contextual UI & levels | **Place is scope:** inner disc (`r < 168`) owns the conversation & privacy commit; outer rim (`r ≥ 168`) owns sliding device knobs. |
| **Body** (QMI8658C IMU) | Physical reality | Self-explaining physical states (face-down = quiet, shake = dismiss/cancel, lift = wake). |

**Coverage invariant:** Every daily action is reachable by voice or by the five core moves (*talk · tap what you see · hold inner glass to mute · slide the rim for levels · flip face-down for quiet*). Pairing, clearing a physical mute and approving a consent card require physical input on the Nano.

---

## 2. Live physical bindings

### 2.1 Buttons (`PWR` and `BOOT`)

The 1.75C has two programmable buttons and **no hardware reset button**. Sections 2.1–2.3 cover the normal Wi-Fi boot. Section 2.4 covers the separate Android Bluetooth boot.

| Input | Hardware path | Live firmware action | Voice equivalent |
|---|---|---|---|
| **PWR short press** | AXP2101 `INTSTS2` (500 ms I²C poll) | Dismiss a ringing timer; otherwise wake/re-arm `LISTENING` (never mutes) | Say `"Jarvis"` / `"cancel timer"` |
| **PWR long press** | AXP2101 `INTSTS2` | Power off completely via `jr_power_off()` (drops all rails; hold PWR 1 s to start; refused during OTA probation) | — |
| **BOOT short** (`200–1500 ms`) | `GPIO0` (~10 Hz poll) | Open or close the control shade | `"set volume / brightness"` |
| **BOOT hold** (1.5 s to under 5 s) | `GPIO0` | Open a 60 s Wi-Fi claim window. The code replaces the shade shortcuts on the panel. The software mirror blacks out those rows. | *Physical only* |
| **Repeat BOOT hold** while that code is visible | `GPIO0` | Request a single Bluetooth boot on a manually muted, idle Nano. Release after about 2 s each time. Face-down mute alone is insufficient. | Paired [HTTP request](PROTOCOL.md#android-local-mode) |
| **BOOT hold** (`≥ 5.0 s`) | `GPIO0` | Panic-home: clear all modals/overlays and return to Home | Double-tap glass |
| **BOOT held during reset** | `GPIO0` strapping | ESP32-S3 ROM downloader (hardware boot mode, not app input) | — |

> **Note on PWR double-tap:** Not supported — AXP2101 `INTSTS2` is polled at 500 ms over I²C, so a ~400 ms double-tap cannot be resolved. Physical privacy mute therefore lives on the inner-disc glass hold and face-down flip.

### 2.2 Glass (CST9217 single-point touch, software-classified)

Touch thresholds (`components/jr_hal/src/input_touch.c`): tap/hold drift slop = **42 px**, swipe travel = **42 px**, long press = **850 ms**, double-tap window = **400 ms**, inner-disc vs rim annulus = **`r = 168 px`** from centre `(232, 232)`.

| Gesture | Inner disc (`r < 168`) | Outer rim (`r ≥ 168`) |
|---|---|---|
| **Tap** | Dismiss a ringing timer → act on rim choice arc or shade control → speak an open detail sheet aloud | Same hit-test for choice arcs (`r223–231`) when an ask or Desk card is active |
| **Double-tap** | **Home** — dismiss overlays and immediately release any Codex/ZeroChat operator lease. A live ask takes priority. [Nano Reef](#nano-reef) has its own double-tap. | — *(rim rolls under a thumb)* |
| **Hold (850 ms)** | **Physical privacy mute / unmute** — commit ring fills to 850 ms; lifting early cancels in silence. Rising chime on unmute, descending chime on mute. | **Ignored** — neutral ripple + legend `RIM - SLIDE FOR VOLUME OR LIGHT` so a slow level slide can never accidentally mute |
| **Top-edge pull** | On the ring, start at `y < 72` and drag mostly vertically down at least 70 px to open the shade. A downward swipe closes an open detail sheet first. | Takes priority over a rim slide. |
| **Vertical slide (↑ / ↓)** | Down selects the next ring screen, up the previous. Either direction closes the shade. | Slide up to raise volume on the left (`x ≤ 232`) or brightness on the right by 5. Slide down to lower it. |
| **Horizontal swipe (← / →)** | On WATCH, step through all 10 dials. Other ring screens open Nano Reef on left swipe or show WATCH for 10 s on right swipe. On the shade, change volume by ±10. | Same horizontal gesture. |

**[Talk](TOUR.md#talk-mode).** Tap the character during a reply to interrupt. Hold the centre to mute. Taps and swipes on the face stay with Talk, even if your finger lifts after the previous screen returns. Wait for the app to reappear before using its controls.

**Apps.** On Home, tap **Apps** while muted, idle or waiting between voice turns. An active conversation, timer or stopwatch can take its place. Swipe up to advance, down to go back, or sideways to close. Tap **Close** for the same exit. Tap a row once to select it. The list ignores row taps while moving. [Character](#character) stays at the top of every page.

| Page | Top | Middle | Bottom |
|---|---|---|---|
| 1 | Watch | Weather | Reef |
| 2 | Inbox | Codex | Status |
| 3 | Focus (25 min) | Breathe (4 cycles) | Controls |
| 4 | Security | — | — |

Focus and Breathe require a physical tap. To change pages one-handed, hold the display steady for about 0.4 s, lower the right edge for the next page or the left for the previous page, then return to centre. Hold the lean for about 0.3 s. A lean can only change pages. Swipe controls work even without a motion sensor.

**Glass 3 shade.** Tap the upper or lower part of the left arc to raise or lower volume by 10. The right arc does the same for brightness. Tap the microphone to toggle privacy or a blank area to dismiss. The shortcut buttons appear when the panel is clear. A physical tap on Focus starts a silent 25-minute session. Breathe starts four silent box breathing cycles. An active desk mode or ringing timer takes precedence.

#### Security Demo

Tap **Security** on Apps page 4 to reboot into the passive Bluetooth Room view. Swipe left to reboot into the opt-in demo Wi-Fi, or swipe down from either view to reboot normally. The microphone and voice services are off throughout. The tile requires a physical tap; a paired operator can use the [guarded request route](reference/security-demo.md).

#### Character

Tap **Apps → Character** or say “Open Character”. The picker starts on your saved face, **Cyber** by default. Nano remembers your choice across restarts. You’ll see it in Talk and on Home when the Glass 3 Auto character is enabled. The watch dial stays the same.

| Gesture | Result |
|---|---|
| Swipe left or tap the right arrow | Preview the next face. The seven faces wrap around. |
| Swipe right or tap the left arrow | Preview the previous face. |
| Tap the face or **TAP TO SAVE** | Save and close Apps. **SELECTED** marks the saved face. Tapping it exits without writing again. |
| Swipe down or tap **SWIPE DOWN TO EXIT** | Return to the Apps page without saving. |

Tilt leaves the preview alone. If Talk takes over, wait for the picker to return. A tap during a spoken reply cuts the audio and leaves your choice untouched.

Voice can browse with “next” and “previous”. Saving in the picker requires a physical tap. You can also save directly from **Character** in the [paired Command Deck](PROTOCOL.md#glass-controls).

#### Nano Reef

![Reef, Abyss and Koi rendered by the firmware with the same sample fish](../images/showcase/nano-habitats.png)

**Apps → Reef** opens the last habitat. If Nano is saving, the tank opens automatically when the save finishes. Wait for the water to appear before tapping.

Eight patches of plankton evolve independently using Conway’s Game of Life. Watch the fish graze as they pass.

| Gesture | What to watch for |
|---|---|
| Tap the water | Food drops and a fresh colony blooms at your fingertip. Tap another spot to spread the food. |
| Double-tap the same spot | The first tap feeds. The second leaves the tank if it lands within 48 px on each axis in under 400 ms. |
| Swipe left / right | Move forward / back through Reef, Abyss and Koi. |
| Tilt gently | The colonies drift with the current. |
| Shake | Bubbles rise and the colonies reseed. A ringing timer or active voice turn takes priority. |
| Swipe up | Clear algae or stir bubbles if the glass is clean. |
| Swipe down | Leave without feeding. |

**Busy tank?** If you see a rejection ripple, tap again. The retry counts as a fresh tap. A swipe or habitat change also clears a pending double-tap.

<details>
<summary>Meet all eight species</summary>

![Eight aquatic species rendered by Nano](../images/showcase/nano-species.png)

| From left to right | 1 | 2 | 3 | 4 |
|---|---|---|---|---|
| Top | Clownfish | Blue tang | Neon tetra | Golden koi |
| Bottom | Mandarin dragonet | Moon jelly | Manta ray | Seahorse |

This view shows the firmware’s pixels at 3×. Watch for the jelly’s trailing filaments and the manta’s wingbeats.

</details>

<details>
<summary>Feed from the paired Command Deck</summary>

Send `POST /api/aquarium?action=feed&x=233&y=180` with the usual control headers. The paired mirror and the glass use the same pixel coordinates. Omit both coordinates for a standard feed. Voice and standard feeds work in the background without replaying pellets on the next visit.

| Response | What to do |
|---|---|
| `400` Invalid coordinates | Send both pixel indices inside the 466 × 466 circle, or omit both. |
| `409` Tank hidden | Wait for `display.aquarium_visible` in `/api/cockpit` before targeting the water. |
| `503` Tank busy | Check visibility again and retry. A targeted feed can lose its view while waiting for the tank. |

</details>

### 2.3 Body (QMI8658C accelerometer)

| Physical motion | Live firmware action |
|---|---|
| **Flip face-down** (~600 ms sustained) | Enter flip privacy mute. Six fresh face-up readings can clear **only** a flip-origin mute. Stale, duplicate or sideways readings interrupt the count. A manual mute stays in place. |
| **Shake** (2 polls, 1.5 s cooldown) | Dismiss a ringing timer, cancel the active voice turn or stir bubbles in the open aquarium, in that order. |
| **Lift after rest** | Weather glance (8 s) while awake/resting; wakes the ESP32-S3 from deep sleep via QMI8658 Wake-on-Motion (`INT1 → GPIO21`). |
| **Tilt** | Scroll the Apps list one page at a time. Tilt also shifts the Home ring, watch reflections, stars and aquarium scenery. |

**The screen stays fixed to the case.** In both Wi-Fi and Bluetooth modes, the edge opposite the USB port is always the top of the screen.

---

### 2.4 Android Bluetooth mode

After the restart, open **Local AI → Connect** and enter the new Bluetooth PIN from Nano. The [Android guide](../android/README.md) covers pairing, model import and serving. The dedicated input loop in `main/phone.c` replaces the normal Wi-Fi gesture map for this boot.

| Physical input | Action |
|---|---|
| Tap glass | Dismiss a card, or run the phone’s tap shortcut when idle and serving. |
| Hold BOOT after `HOLD BOOT TO TALK` appears | Wait about 350 ms for `RELEASE TO SEND`. Speak while held. Release to send, or reach the 8 s cap. A fresh release and hold is required for another turn. |
| Face down | Abort capture or transfer. Missing orientation, a reading at least 250 ms old or loss of the authenticated session also aborts it. |
| Swipe down while idle | Restart in normal Wi-Fi mode. Without a connected phone, Nano also restarts after 120 s of inactivity. |

Synthetic touches are ignored. The microphone stays muted except during physical push-to-talk. The screen dims after 45 seconds of inactivity outside PIN entry.

## 3. Precedence rules

The full-screen updater consumes touch events until the update or startup check ends. A tap or hold during an update cannot act on a hidden button or approve a card. Keep the board powered during the [startup check](BUILD.md#daily-wi-fi-ota--operator-commands).

Home owns the idle hints. On Watch, Weather, Status, Desk and Activity, the privacy indicator remains visible without repeating the idle text. Alerts, lease prompts and watch style names can still appear.

For normal use, the highest priority appears first.

| Priority | Owner | Behavior |
|---|---|---|
| **1** | **Buttons (`PWR`, `BOOT`)** | Always active regardless of screen/modal state. |
| **2** | **Body (Flip / Shake)** | Physical reality outranks glass state; face-down silences the mic immediately. |
| **3** | **Commit ring** | An 850 ms inner-disc hold in progress cannot be stolen mid-hold. |
| **4** | **Active Ask / Consent / Codex card** | Owns taps and choice arcs (`r223–231`); double-tap exits Codex lease but never steals a live local ask. |
| **5** | **Ringing Timer** | Physical tap, shake, or PWR short dismisses the ringing alarm cleanly before normal screen actions run. |
| **6** | **Talk** | A tap cuts off a spoken reply. Hidden controls ignore touches and launcher tilt. |
| **7** | **Apps, Character or Nano Reef** | The visible screen owns taps and directional swipes. A physical hold still controls privacy. |
| **8** | **Rim level arcs (`r ≥ 168`)** | Vertical slides control volume or brightness outside the top-edge pull gesture. |
| **9** | **Ring & Shade navigation** | Spatial ring swipes, detail sheets, watch style stepping, and shade controls. |

---

## 4. Feedback classes & synthetic provenance

Every input answers with a distinct visual and audio class (toggleable via `set_ui_sounds` or Command Deck, except privacy/alarm safety tones):

| Feedback class | Visual on glass | Audio cue |
|---|---|---|
| **Accept / Nav** | Expanding cyan ripple | Subtle tick (`JR_CUE_TICK`) |
| **Dismiss** | Surface closes | Soft dismiss (`JR_CUE_DISMISS`) |
| **Adjust (rim levels)** | Live rim arc + readout (no per-step ripple) | Endpoint tick at limits (`10` / `100`) |
| **Commit (privacy)** | Filling commit ring closes | Rising sweep (`500→1100 Hz`) on unmute; falling (`1100→500 Hz`) on mute |
| **Abandon hold** | Commit ring drains | Silence (never punish exploration) |
| **Unbound (e.g. rim hold)** | Neutral ripple + hint caption | Silence |
| **Refuse / Limit** | Dim feedback | Falling refusal / limit cue |

**Physical authority boundary:** HTTP endpoints (`/api/debug/input`, `/api/input/tap`) inject events tagged `synthetic`. Synthetic inputs may walk the ring and open sheets for diagnostics, but firmware refuses to let synthetic events clear physical privacy, approve consent, dismiss physical safety prompts, or override a companion lease.
