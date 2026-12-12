# Interface cues and the speaker mute

The Nano synthesizes eight control sounds and 112 expression sounds at 24 kHz.
[`cue.c`](../../components/jr_core/src/cue.c) decides whether a cue may play
and renders the samples. `jr_audio_play_cue()` shares the chime playback lane.
A busy speaker drops cues instead of playing them late.

## Expression sounds

Each of the sixteen moods has a short score of two or three notes. The seven
styles play the same score with different pitches, tones and accents.

| Style | What to listen for |
|-------|--------------------|
| Cyber | A clear, glassy attack. |
| Vintage | A gentle upward bend into each note. |
| Clay | A pluck that starts above pitch and fades quickly. |
| Nova | A bright synth glide with a shimmering octave. |
| Ruby | Jazz vibrato and a strong first beat that gives three-note phrases a waltz feel. |
| Vega | A short bass punch an octave below Cyber. |
| Iris | A clear high tone with a softer perfect fifth and an accent on the second note. |

A raised cosine fades each end to zero. The longest sound lasts 260 ms
and needs 12,480 bytes of temporary PCM.
The firmware tries PSRAM first. It stores no recorded audio for these cues.

An accepted paired expression can play once on arrival or when its face
changes. The gate permits at most one per second. It requires idle voice,
**UI Sounds** on, an unmuted speaker, Awake or Ambient mood and no OTA.
On Air and silent Do Not Disturb also suppress it. Synthetic touch events
never count as paired expressions. The animation works with sound off.

## Preview the sounds

With CMake and a C compiler, render the samples used by the firmware.
The final command uses the [offline preview prerequisites](../CODEX.md#try-the-command-deck-offline).
It embeds the WAVs in a local HTML file. Open **CODEX → Expressions**,
select a style and a face, then press **Preview sound**.

```sh
cmake -S host -B .build_logs/cues
cmake --build .build_logs/cues --target jr_render_cues
.build_logs/cues/jr_render_cues .build_logs/cues
python3 scripts/preview-deck.py --cues .build_logs/cues
```

To compare the same greeting across the four characters, play
`cue-nova.hello.wav`, `cue-ruby.hello.wav`, `cue-vega.hello.wav` and
`cue-iris.hello.wav` in `.build_logs/cues`. Regenerate older sample folders
before using `--cues`. The preview builder expects all 112 files.

## Findings & gotchas

**[2026-11-10] `s_muted` in jr_audio is the DAC's mute, not the owner's**
`s_muted` (`jr_audio.c`) is true at boot, after a session ends (`JR_CMD_MUTE_DAC_NOW`), after a barge-in and in sleep. The owner's mute is `s_voice_privacy_paused || s_flip_muted` in `main.c`; muting ends the session, which sets `s_muted`. A tone has to open the DAC to be heard, and `earcon_commit()` did it with `jr_audio_dac_unmute()`, which stores `s_muted = false` for good. After any chime or sweep the device reported itself unmuted (`jr_audio_dac_muted()` false, the health verdict stopped showing the mute) until the next session end.

**[2026-11-10] The fix is two rules, pinned in `jr_core/dac_mute.h`**
Every tone sounds or stays silent under the owner mute according to one table, `jr_dac_mute_sounds_under_owner_mute()` in `components/jr_core/src/dac_mute.c` (the owner mute is read through `jr_audio_set_owner_mute_probe`, registered in `main.c`). The interface cues stay silent. Every tone that existed before them (the mute and unmute acknowledgement sweeps, the diagnostic chirp, the ask-miss sweep, the board-done chime) sounds exactly as it did. To make one respect the mute, flip its row. A tone that plays opens a muted DAC only for its own length: `s_cue_restore` is set, and the feeder mutes the DAC again once the ring is empty and no tail is sounding. A real unmute or mute (`jr_audio_dac_unmute`, `sink_mute_now`) clears the flag. `jr_audio.c` cannot compile on the host, so `host/test_cue.c` pins the same transitions on a pure model, for every tone kind.

**[2026-11-10] Synthetic input is marked at the HAL and carried by one bool**
`/api/debug/input` goes through `input_touch.c:557`, which ORs `JR_INPUT_FLAG_SYNTHETIC` into the event; the input loop in `main.c` already derives `physical` from it. Every `ui_cue()` call passes `physical`, and `jr_cue_allow()` rejects injected input. `main/tests/test_ui_cue.py` runs the production `ui_cue()` against the real gate and fails if the source stops being passed.

**[2026-11-10] Levels**
Peak amplitudes are 2 to 4 percent of full scale at volume 100 (-36 to -28 dBFS), against 8 percent (-22 dBFS) for the chime. The codec's own volume applies on top. Rendered files and measurements: `docs/evidence/audio-cues-2026-11-10/`.

**[2026-11-10] A cue is silent in any phase where the microphone is open**
`jr_cue_phase_blocks()` refuses LISTENING, THINKING, SPEAKING and ASKING. With always-ready listening that is most of an unmuted device's day, so cues mostly sound while idle, reconnecting or in backoff. This is the conservative reading of "never into an open microphone"; loosen it in one place if the AEC makes it safe.

---

## Primary sources

| Source | Notes |
|--------|-------|
| `components/jr_audio/src/jr_audio.c` | `earcon_claim`, `earcon_commit`, `cue_settle_mute`. |
| `components/jr_core/src/cue.c` | gate, level, generator. |
| `host/render_cues.c` | renders the WAVs from the same generator. |

---

## Controls

The Command Deck **UI Sounds** switch persists in NVS under `app/ui_sounds`.
The paired API exposes it through [`/api/glass`](../PROTOCOL.md).
The host WAVs reproduce the samples before codec volume and speaker response.

## See also

- [audio-es8311-es7210.md](./audio-es8311-es7210.md) — the codec and amplifier behind the DAC mute.
- [playback-jitter.md](./playback-jitter.md) — why earcons are tracked apart from replies.
