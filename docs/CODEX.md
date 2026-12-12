# Codex Studio and the Command Deck

Use the browser to try expressions, crop images or design a card. Run the
[CLI demo](#preview-the-cli-demo) to send a four-step check-in from a
terminal or Codex. The microphone can stay muted throughout.

## Try the Command Deck offline

The [preview generator](../scripts/preview-deck.py) packages the
[firmware's web interface](../main/diagnostics.html), sample readings and
display frames in a single HTML file. The offline page blocks network
connections and leaves browser pairing credentials alone. No board, server
or API key is needed to open it.

From the repository root, use Docker and a Python 3 virtual environment
to generate the file.

```sh
python3 -m pip install pillow numpy
docker build -t jarvisnano-hosttests -f scripts/host-tests.Dockerfile .
python3 scripts/preview-deck.py
```

Open `.build_logs/deck/Command-Deck.html` directly in a browser with
`DecompressionStream` support. Look for **OFFLINE PREVIEW** at the top.
Choose **Apps tour** for the nine destinations and the gesture guide.
**Voice tour** shows how the wave follows speech. **Update tour** follows
a firmware upload. **Expressions** cycles through all seven styles in 21 seconds.
Each page shows the same sixteen moods for three seconds.
The four silent clips use scripted inputs. Press Escape or select **Close** to return to the controls.

1. On **Deck**, swipe across the mirror or focus it and use the arrow
   keys. Visit Watch and try the ten dials, including Orrery and Reactor.
2. Select **Reef → Open Aquarium**. Tap the visible tank to feed the fish.
   Try **Shake Bubbles** and switch between Tropical Reef, Deep Abyss and
   Zen Koi.
3. Select **CODEX → Cards → Choice → Send to panel**. Click **TESTS** in the
   simulated panel banner. Look for the sample response in **Physical
   response** and **Recent taps**. The simulator offers buttons for
   choices only. It cannot grant consent.
4. Select **Progress**, move the slider and send the card. Move the slider
   again and choose **Update card**. Finish with **Passed** or **Failed**,
   then **Dismiss card**.

By default the reef uses recorded frames. For continuous motion, compile
the [aquarium renderer](../components/jr_display/src/aquarium_gfx.c)
with a local Clang that supports `wasm32` and `wasm-ld`. Once the first
render has finished, run `python3 scripts/preview-deck.py --reuse --build-wasm`.
The `--reuse` option repackages cached frames without Docker. Omit it after
changing the display scenes.

## Send an expression or a picture

Open **CODEX → Expressions**. The first row offers **Cyber** (the default),
**Vintage** and **Clay**. The second offers four characters.
**Nova** pairs a cool blue bob with a shimmering synth glide. **Ruby** leans
into the beat with a touch of jazz vibrato. **Vega** delivers a slower,
deadpan reaction with a punch of bass. **Iris** looks around through a
violet visor. Try `wink` to see one lens close while the other stays open.

[![Nova, Ruby and Vega on the round display](../images/showcase/crew.png)](../images/showcase/reactions.gif)

[Watch all 112 reactions](../images/showcase/reactions.gif) or pick a style
and browse its two pages of faces. Add an optional caption of up to 32
displayable ASCII characters and choose how long it stays up. The browser
previews the pose locally. Choose **Send expression** to start the animation
on a paired Nano.

The [firmware renderer](reference/glass-preview.md#rendering-the-expressions)
and [synthesizer](reference/interface-cues.md#expression-sounds) work offline.
With **UI Sounds** on, a new expression can play a short motif while the
Nano is idle and unmuted. Editing just the caption or duration stays silent.
For **Preview sound** in the offline browser, [build the preview with audio](reference/interface-cues.md#preview-the-sounds).

Try **Images** to frame a JPEG, PNG
or WebP. Drag to pan, use the zoom slider or rotate in quarter turns.
The browser accepts up to 12 MB and 32 megapixels. Only the round
466 × 466 frame is sent to your device.

With a paired board, an agent can choose a reaction or send an image.

```sh
python3 scripts/jarvisctl.py codex express thinking "Running tests" --ttl 5 --json
python3 scripts/jarvisctl.py codex express proud "All green!" --ttl 6 --json
python3 scripts/jarvisctl.py codex express wink "Nice one" --style vintage
python3 scripts/jarvisctl.py codex express party --style clay
python3 scripts/jarvisctl.py codex express scanning "Checking the build" --style nova
python3 scripts/jarvisctl.py codex express wink "First take" --style ruby
python3 scripts/jarvisctl.py codex express oops "Spoke too soon" --style vega
python3 scripts/jarvisctl.py codex express wink "Nice one" --style iris
python3 scripts/jarvisctl.py codex image images/showcase/reef.png --ttl 10 --json
```

Run one command at a time. Let the previous one expire before starting
another. Choose `hello`, `curious`, `thinking`, `happy`, `proud`, `oops`,
`sleepy`, `love`, `listening`, `scanning`, `wink`, `laughing`, `alert`,
`working`, `success` or `party`. Both `demo` and `express` take
`--style cyber|vintage|clay|nova|ruby|vega|iris`. The CLI accepts 2 to 30 seconds
and defaults to six seconds for expressions. Add `--preview` to inspect the
message offline.
Images need Pillow and a single-frame PNG, JPEG or WebP
up to 32 MiB and 50 megapixels. Use `--preview --save-preview round.png`
with a new filename to inspect the centre crop first.

An expression uses the sequenced agent inbox with `kind` set to
`expression`. In `title`, use the bare name for Cyber (`wink`). For the other
styles, use `vintage.wink`, `clay.wink`, `nova.wink`, `ruby.wink`,
`vega.wink` or `iris.wink`. Put the caption or an empty string in `body` and an empty array
in `actions`.

Image uploads use the authenticated canvas route with `idle=1`.
The CLI checks the returned
CRC32 against the exact RGB565 bytes sent. A receipt confirms delivery.
The display consumes the buffer at the next frame boundary and releases
it after fading out. The browser keeps the upload's `canvas_id` so that
**Clear image** only removes that upload. An expired receipt or a newer
photo requires a fresh upload. Neither command answers a consent request.

## Six card presets

Choose **Studio** or the **CODEX** shortcut. Edits stay in the local
preview until you select **Send to panel** or **Update card**. On a paired
Nano, responses come from the physical screen. The studio lists up to
five recent taps.

For consent, the two action IDs and labels must read **Deny**, **Allow**
in that order (case insensitive). Use **Choice** for custom labels.
Hiding or replacing the prompt cancels a hold, even if the text is identical.

| Preset | Try it | Interaction on the Nano |
| --- | --- | --- |
| **Choice** | Offer two or three distinct options such as DIFF, TESTS and HOLD. | Tap one option to return the selection. |
| **Consent** | Ask a specific yes/no question. | Tap **Deny** or hold **Allow** for 0.8 seconds. |
| **Progress** | Set 0–100% with the slider. Send each update when ready. | A single tap leaves progress visible. Use **Dismiss card** in Studio or let it expire. |
| **Notice** | Show a brief handoff such as “Review ready”. | Tap to dismiss. |
| **Passed** | Summarize a successful result in green. | Tap to dismiss. |
| **Failed** | Start the title with `FAIL` or `ERR` to keep the red result style. | Tap to dismiss. |

Use plain English letters, numbers and basic punctuation. Leave out web
links. Titles allow 24 characters, messages 48 and choice labels 12.
Progress reserves five message characters for the percentage. Use **Show
for** to choose a lifetime from 15 seconds to ten minutes. The default is
one minute.

Cards work without a voice lease. **Claim 5 min** pauses voice.
**Release** clears the remote card and canvas and preserves privacy mute.
If the panel is busy, let the current interaction finish.

## Preview the CLI demo

Run this from the repository root with Python 3.10 or later. On Windows
use `python` if that is your Python 3 launcher.

```sh
python3 scripts/jarvisctl.py codex demo --preview
python3 scripts/jarvisctl.py codex demo --style iris --preview
```

Preview uses sample readings. It skips network calls, credential lookup
and delays. The sequence moves from hello to curious, thinking and proud.
The thinking face reports free PSRAM. Add `--json` for all four frames
and the final readings. The renderer averages 100 frames, so the reported
rate can still include idle time. Older firmware without expressions uses
three progress cards and a result.

## Check a paired Nano

Set `JARVIS_DEVICE_HOST` in the terminal that will run the command, or pass
`--host` with the same local hostname you paired. Use a trusted network
because the device's HTTP connection is unencrypted.

```sh
python3 scripts/jarvisctl.py codex demo
```

The CLI reads back each step before reporting it as confirmed. The final
reaction stays up for ten seconds. Earlier steps expire in eight seconds
if the process stops. Mute the Nano or turn off **UI Sounds** for a silent demo.

For a new connection, [pair the CLI](BUILD.md#pair-the-cli) first.
**Pairing rotates the existing credential.** Skip this step if already
paired. Keep credentials and pairing codes out of prompts, commits and
issue reports.

## Run it from Codex

With the repository open and the paired host available in Codex's shell,
give Codex this instruction.

> Run `python3 scripts/jarvisctl.py codex demo --json` once. Report whether
> the device confirmed all four frames and quote the final reading. If busy
> or unpaired, stop. Leave the microphone, pairing and other tasks alone.

Live success requires `verified: true`. Readback confirms the firmware's
card state. Check the physical display to confirm the pixels appeared.
The demo sends only the scripted text and device readings.

If the device is busy, wait for the current task, conversation, update or
consent prompt to finish. The demo takes no operator lease. It checks for
an empty card slot and uses a unique session with sequential updates.
If another client changes the card, the demo stops without retrying or
clearing it.

For real build progress, [the CLI](../scripts/jarvisctl.py) also provides
`run --title "Tests" -- python3 -m unittest scripts.test_jarvis_desk`.
That command runs local code and can send lines of its output to the
display. Use it only for commands with shareable output.
