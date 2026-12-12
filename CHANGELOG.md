# Changelog

Notable user-facing changes to the supported JarvisNano 1.75C product are
recorded here. Historical ESP-Claw, XIAO, and original-1.75 development notes
are preserved in [`docs/ARCHIVE/CHANGELOG-v4.md`](docs/ARCHIVE/CHANGELOG-v4.md).

## Unreleased

### Iris joins Codex Studio

- Choose **Iris** for a violet visor and two ice-blue lenses that move and
  blink independently. Each of the 16 moods has its own animation and sound,
  bringing the collection to 112 reactions across seven styles.
- Try `python3 scripts/jarvisctl.py codex demo --style iris --preview` offline.
  Both `demo` and `express` accept `--style iris`. Existing Cyber titles stay
  unprefixed.

### The glass at rest (2026-09-02)

- The face tells three more states apart: **resting** (WHISPER/DREAM, a slit
  breathing once every three seconds), **muted** (privacy, the same closed
  iris held still in gold), and **linking** (a dot orbiting the bezel while
  the session connects). All three are procedural clips from the existing
  generator; 0.93 MB more art, 1.33 MB of partition left.
- The faces ship separately from the app. `jarvisctl art` pushes the whole
  art partition over Wi-Fi (`POST /api/ota/assets`); a firmware that names a
  clip the partition lacks shows that face's parent (idle or thinking) once
  and says so, instead of retrying twice a second.
- The display has a cadence. The engine drew 24 frames a second of a dark
  DREAM face, 63 % of core 0; the ladder now sets 24/12/6/3 fps per rung and
  a touch restores 24 before the next tick. On USB the ladder stays AWAKE,
  so the saving is a battery one.
- `main.c` is four files over one header: HTTP routes, power, device tools,
  and the wiring. 140 functions before and after, image size unchanged.

### Six watches, cut for a luxury device (2026-09-02, evening)

- The owner on the first cut: *"those watches very low quality, you can do
  much better. This is a luxury device."* The watch is now a dial and hands
  in two materials. The dial is baked art (DIVER, DRESS, PILOT, FUTURE,
  cut from concept sheets; MINIMAL draws its own warm-white dial; JARVIS
  keeps its black disc). The hands are anti-aliased bevelled polygons with a
  hairline outline, a soft shadow and lume, drawn over the art; the seconds
  hand sweeps between the 1 Hz ticks. DIGITAL is retired.
- Complications read the device, never invent: DIVER shows the day in its
  window; PILOT's three sub-dials are seconds, battery and today's
  temperature; FUTURE carries the date, the weather glance with hi/lo
  (dimmed when stale or absent), battery and link cells in the shell's own
  type.
- A dial the art partition lacks falls back to the black stand-in dial for
  that style, once, logged; a swipe on WATCH still steps the six styles
  (JARVIS, DIVER, DRESS, PILOT, MINIMAL, FUTURE), kept in NVS.


- The dial is the screen, not its backdrop. The ring's veil, which pushes
  the reactor back behind every screen, was halving the baked dials too
  (the diver's lume measured 62 against 130 in the art). A settled WATCH
  showing its dial is no longer veiled; a sheet or the shade over it still
  is.

### Muted is a watch, and the weather comes back (2026-09-02)

- Mute the microphone and the glass becomes a dim watch five seconds later:
  brightness 22, six frames a second, the rest gear, even on the cable. A
  touch, a pickup or a question lights it, unmuting wakes it, and a muted
  device that is mid-answer stays readable.
- Up is up. The CST9217's Y axis is inverted against the panel on the
  1.75C: an upward finger read as a downward swipe, so volume and
  brightness fell on every "up", the shade's top edge was the physical
  bottom and the ring walked backwards. The HAL now mirrors Y at
  acquisition; left and right were never affected.
- A weather fetch that fails is retried from any screen every two minutes
  until it succeeds, instead of leaving `NO WEATHER` on the glass for ten
  minutes. The morning's outage was upstream: Open-Meteo answered the
  gateway with HTTP 200 and the text `Unexpected error while streaming
  data: allEndpointsUnavailable`.

### Hands elsewhere (2026-09-02)

- Proven on the device the same evening: a spoken job reached the board in
  6.3 s, and a job completed from a desk was announced on the glass at the
  next poll. Board results are projected inside `execute_tool` as well, so a
  raw portfolio can no longer overflow the reply budget.
- The worker is the gateway. Each poll claims one open job and settles it
  in the same call: a goal naming a repository goes to the managed sandbox
  coding agent and comes back as a branch; anything else is researched with
  the owner's own notes as context, filed in the company brain, and spoken
  in 300 characters. Nothing runs on any other machine.

- Jarvis can delegate. `delegate_task` puts a spoken job on the JarvisMCP
  coordination board and returns at once; `delegated_tasks` lists the board
  by voice; every 90 s while awake the device polls the board and announces
  a finished or blocked job once (spoken with a live session, a caption when
  muted, always an ACTIVITY row). `tools/board-worker/worker.py` is the
  other end for any machine with Claude Code or Codex. The project id is
  `project_id` in `POST /api/tools/config`.

### Three quiet faces (2026-09-02)

- The face now tells rest, privacy and connecting apart. RESTING is the iris
  asleep (a slit that breathes once every three seconds), MUTED is the same
  closed iris in gold with the bezel lit, LINKING is a dot orbiting the bezel
  while the reactor idles. All three are baked from the same generator as the
  live faces, slow on purpose (8–12 fps), and cost 0.93 MB of the emote
  partition.

### The glass (2026-09-01)

- Search works by voice. `execute_tool` runs on the device's legacy route
  behind a device-side read-only allowlist, and `search_tools` returns a
  compact projection with web search, weather and Wikipedia pinned. One tool
  call per question.
- A new ring: JARVIS, WATCH, **WEATHER** (Fort Lauderdale, live, with its age),
  **STATUS** (the device at a glance: LINK and TOOLS lamps, the battery arc
  with the percentage inside it, Wi-Fi bars with the dBm, and a sheet of nine
  facts — battery, power, Wi-Fi, IP, link, tools, desk, radio power mode,
  update), DESK only while an agent or companion is live, and
  **ACTIVITY** (the last three things Jarvis did). TOOLS is gone.
- The glass can talk about what it shows: tap an open sheet on WEATHER, WATCH
  or ACTIVITY and the assistant says it aloud.
- The device deep-sleeps when it is not in use: ten minutes into DREAM on
  battery (25 minutes still face-up, 10 minutes face-down) the chip sleeps,
  never on USB, never mid-update, never with a companion in. Lift it (the
  IMU's own motion engine), tap it, or wait for the four-hour check-in, and it
  boots back the way it went, listening if it was listening. STATUS's RADIO
  row shows the one other power mode: Wi-Fi modem sleep while resting.
- A deaf session gets a fresh one: two utterances in a row with no server
  frame back within seven seconds and the device reconnects instead of
  listening to a wall. STATUS gained a CHIP row (die temperature) and a
  `RUNNING HOT` headline at 70 °C; DESK left the sheet (the ring already says
  it). The weather can refresh while no session is open. Asked what it can
  do, Jarvis now names its tools.
- Jarvis is the owner's personal AI, not a household butler. The persona
  said "butler" and "serve", so Gemini invented a domestic scope and declined
  anything outside it ("my focus is your domestic assistance"). It now knows
  it exists to help with the owner's life and work through the Jarvis tools,
  never says a subject is outside its role, and answers when in doubt instead
  of staying silent. The tool allowlist gained notes into memory, the work
  board, the CRM calendar and Overwatch (destructive method names stay refused
  on the device); a spoken "remember" no longer waits for a tap; recall is
  projected to fit the model's slot.
- **Privacy is the microphone.** The privacy flag used to gate only the
  automatic re-arm, so any other road into a live session (a text turn from
  the desk route, a companion, a reconnect) brought the uplink up under a gold
  ring that said MUTED. Now every mic frame is zeroed before the VAD and the
  uplink while privacy is on, whatever the session is doing: no level, no
  speech detection, nothing from the room leaves the device. Text turns still
  work, and answer in three seconds because the server hears a quiet room
  rather than nothing.
- Smarter on battery. The CPU runs in gears: 240 MHz whenever anything is
  happening, 160 MHz at rest on the cell, chosen from measured idle share
  (the renderer is half of core 0; 80 MHz would starve it). Below 20 % the
  rest ladder runs four times faster, so a device that is running out rests
  in seconds and deep-sleeps in six minutes. The speaker's pre-roll adapts:
  600 ms, stepping up after a reply with a hole and back down after clean
  ones. STATUS shows the gear on its CPU row; `/api/diag/tasks` carries
  per-task run-time counters.
- Hold PWR to power off completely: the PMIC drops every rail, the lowest
  state the board has, and only a one-second hold of PWR starts it again.
  Charging keeps working while off. The battery readout the long press used
  to give lives on STATUS and in Jarvis's mouth.
- Lift to glance: picked up after a rest, the weather shows for eight seconds
  and the glass goes home by itself. A first fetch with rain in the day leaves
  one "RAIN TODAY" line.

- Removed the SETTINGS screen. The firmware-update ring now draws on every
  screen; UPDATE and SLOT rows moved to the POWER sheet; volume and brightness
  readouts live on the control shade.
- TOOLS shows all eight declared tools and lights the one that actually ran.
- The DESK sheet heads with the (marked, shortened) task title.
- One battery alarm colour on one rule: red below 20 %, never while charging,
  on both the rim and the POWER arc.
- The orbit rail stays inside its r185–194 band.
- Panic-home (BOOT held 5 s) also clears test patterns, pushed canvases, the
  touch challenge and the demo reel, and releases the brain surface correctly.
- Rapid taps on the shade's volume arc no longer fire double-tap-home; a single
  tap on an HTTP-opened shade no longer closes it.
- The watch-peek caption leaves with the peek.
- Synthetic swipes walk the ring under a companion lease (taps and holds stay
  physical-only); the "lease freezes the glass" report was a measurement
  artifact of that guard.
- The OTA "DO NOT UNPLUG" caption is pinned until the upload ends.
- `POST /api/agent/link` requires the control-intent header like every other
  mutating route; `/api/demo` answers honestly when the reel cannot start.

### Product target

- Made the 32 MB **Waveshare ESP32-S3-Touch-AMOLED-1.75C** the only
  release-gated target.
- Replaced the generated ESP-Claw composition with a plain ESP-IDF 5.5.4 image
  rooted at `main/` and `components/jr_*`.
- Added a 32 MB DIO partition layout with two 4 MB application slots, emote
  assets, WakeNet models, storage, and rollback metadata.
- Kept the original 16 MB board and XIAO material as explicitly labeled
  hardware/history references; the release build refuses mismatched targets.

### Voice and audio

- Fixed choppy replies. The speaker now runs behind the network with an
  adaptive jitter buffer (600 ms pre-roll, 1000 ms refill after a hole) and a
  96-deep WebSocket receive queue; measured cause was Gemini pacing native
  audio near real time with 0.8–1.34 s stalls. Zero underruns and zero dropped
  frames across the confirmation turns, from seven underruns and an 834 ms hole
  before. Counters at `/api/device/health` (`playback`, `rx`), reset via
  `POST /api/debug/audio-stats?reset=1`, knobs via
  `/api/debug/gain?preroll=&refill=`; `jarvisctl status` reports them.
- `/api/debug/gain` reports device state (mic, ref, vol, speakmic) instead of
  echoing the request.
- Moved Gemini Live framing and WebSocket state into `jr_transport` with bounded
  reconnect, backpressure, and event queues.
- Runs ES7210 capture and ES8311 playback on one native 24 kHz duplex clock;
  AEC-clean uplink is downsampled to 16 kHz and Gemini output remains 24 kHz.
- Made Gemini server VAD the normal interruption path. Local barge remains a
  measured diagnostic fallback after echo-triggered self-interruption caused
  reply hiccups.
- Added PSRAM-backed uplink/playback buffering, electrical audio taps, VAD
  decision logs, task watermarks, and explicit DAC/transport counters.

### Round-screen experience

- Shipped one CO5300 compositor with baked reactor faces, listening halo,
  captions, choices, Watch, controls, Desk/Tools/Settings spaces, remote canvas,
  and bounded operator surfaces.
- Consolidated physical input: global left-edge volume, right-edge brightness,
  horizontal space navigation, top-edge controls, glass-hold/flip privacy,
  PWR listen/battery, and BOOT controls/ROM recovery.
- Removed the unreliable continuous circular-rotation experiment and its dead
  event/state path.
- Added physical provenance so synthetic input cannot clear privacy, approve
  consent, answer asks, or escape operator ownership.

### Tools, diagnostics, and OTA

- Added typed JarvisMCP `/device/v1/invoke`, fixed safe tools, catalog discovery,
  policy-gated execution, local persisted level tools, and physical approval for
  the bounded `remember` write.
- Added the Orbit Console, paired Desk/operator clients, 128 KB incident log,
  display mirrors, panel-touch challenge, audio self-test, and evidence-first
  host tooling.
- Added trusted-LAN dual-slot OTA with power/network/memory preflight, inactive
  slot writes, 45-second health eligibility, a 120-second rollback deadline,
  and privacy-safe recovery.
- Kept signed application verification and authenticated update transport as
  explicit public-release blockers.

### Repository and documentation

- Rebuilt the README, documentation map, architecture, hardware, protocol,
  build, security, support, contribution, release, and debugging guides around
  the live 1.75C product.
- Archived completed/superseded plans and labeled dated subsystem research.
- Replaced dead public commands and original-board defaults with fail-closed,
  current paths.
- Added deterministic host suites, cockpit JavaScript validation, secret and
  identifier scanning, link validation, and clean generated-artifact ignores.

## Release gates still open

- One clean 30-minute natural conversation soak with playback-gap telemetry.
- Byte-budgeted, cursor-bearing JarvisMCP catalog projection under the Gemini
  result limit.
- Physical confirmation of final PWR, BOOT controls, and BOOT pairing semantics.
- Signed images, authenticated encrypted OTA, and attended at-rest credential
  protection.
- Exact third-party notice bundle and dependency inventory for binary releases.
