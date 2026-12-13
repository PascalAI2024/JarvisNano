<h1 align="center">
  <a href="https://pascalai2024.github.io/JarvisNano/"><img src="images/showcase/hero.svg" width="100%" alt="JarvisNano — an open-source voice companion for your desk"></a>
</h1>

<p align="center">
  <a href="https://pascalai2024.github.io/JarvisNano/"><strong>Explore the showcase</strong></a> ·
  <a href="https://pascalai2024.github.io/JarvisNano/deck/"><strong>Open the simulator</strong></a> ·
  <a href="docs/START_HERE.md">Start here</a> ·
  <a href="docs/BUILD.md">Build &amp; pair</a> ·
  <a href="DOCUMENTATION_MAP.md">All docs</a>
</p>

**JarvisNano** puts a voice assistant and a second screen for Codex on a 1.75-inch round display. Ask for 25 minutes of focus, follow a build from your desk, then tap the glass to choose what runs next. While you wait, feed the fish.

<p align="center">
  <a href="https://pascalai2024.github.io/JarvisNano/#studio"><img src="showcase/media/cyber.webp" width="30%" alt="Try Cyber’s glowing blue expression in the studio"></a>
  <a href="images/showcase/watches.png"><img src="showcase/media/orrery.png" width="30%" alt="Orrery, a miniature solar system. View all ten watch faces"></a>
  <a href="https://pascalai2024.github.io/JarvisNano/deck/"><img src="images/showcase/reef.png" width="30%" alt="Deep Abyss aquarium. Open the simulator to feed the fish"></a>
  <br>
  <sub>112 animated reactions &nbsp; · &nbsp; 10 watch faces &nbsp; · &nbsp; 3 reef habitats</sub>
</p>

## Try it in your browser

[Watch the 34-second reel](https://pascalai2024.github.io/JarvisNano/) or [pick a mood](https://pascalai2024.github.io/JarvisNano/#studio) and turn on sound. Try **Scanning** in Cyber, Vintage and Clay. The same request gets a radar sweep, a magnifying glass or a spinning dial.

The [Command Deck simulator](https://pascalai2024.github.io/JarvisNano/deck/) uses sample data and runs locally after a roughly 30 MB download. No board, account or API key required.

- Choose **Reef → Open Aquarium**. Tap the water to feed the fish and spark a plankton bloom. [Meet all eight species](docs/INPUT_MAP.md#nano-reef).
- Choose **Codex → Cards → Choice → Send to panel**. Pick **TESTS** on the simulated display and look for the reply under **Physical response**.

[Build a portable demo](docs/SHOWCASE.md#share-a-portable-copy) or [run the Deck offline](docs/CODEX.md#try-the-command-deck-offline).

## Life on the desk

**[Choose your character](docs/TOUR.md#choose-a-character)** in **Apps → Character**. Swipe to preview seven faces, then tap to keep one. Cyber is the default. Your choice stays on Home, in Talk and across all 16 reactions, even after a restart.

Start talking from a watch, Apps or the reef and [Talk fills the screen](docs/TOUR.md#talk-mode). The bars follow your voice. Ask **“Give me a wink”** to see your character react. Your screen returns after the conversation.

[![Cyber listens, thinks, speaks and winks in an offline preview](docs/evidence/talk-2026-12-12.png)](docs/reference/glass-preview.md#replaying-a-conversation)

**“Jarvis, give me a tour.”** Nano opens one screen at a time and waits while you practise. Say **next**, **repeat** or **stop the tour**. Ask **“What can I do here?”** after a swipe. [Nine-stop guide](docs/TOUR.md) · [Try the browser walkthrough](https://pascalai2024.github.io/JarvisNano/deck/#tour)

| What you want | How it works |
| --- | --- |
| **Hands-free conversation** | Gemini 4 Live handles speech over Wi-Fi with your API key. Tap during a reply to cut in. [Adaptive voice](docs/ADAPTIVE_VOICE.md) can ask for a second opinion. |
| **Local controls** | Open **Apps**, swipe or tilt to change pages, then tap to select. Timers, Focus, Breathe, watch faces and the reef run on the board. [Gesture guide](docs/INPUT_MAP.md) |
| **Android preview** | In [Bluetooth mode](android/README.md), hold **BOOT** to speak. The phone runs Vosk and Qwen3-0.6B offline. Nano shows a short reply. Return to Wi-Fi for Gemini, the dashboard and updates. |

**Privacy on the glass.** Hold the centre for about a second to mute the microphone. Look for the gold ring. For a temporary pause, turn Nano face down. Turning it upright again leaves a manual mute in place.

<details>
<summary><strong>Voice data, costs and Android test status</strong></summary>

During a cloud voice session Nano streams 16 kHz microphone audio to Gemini and plays replies at 24 kHz. The wake word and echo cancellation run on the ESP32-S3.

**Auto** can send one text question to a separate Gemini session with no tools or microphone stream. The limit is three attempts per rolling ten minutes. Extra provider charges may apply. Select **Deck → Voice depth → Fast** to disable second opinions until restart. The [tool catalogue](docs/PROTOCOL.md#built-in-voice-tools) covers 25 local handlers and six optional JarvisMCP gateway tools.

The Android 15 emulator imported both models and answered a text question locally with Qwen. Physical phone pairing, a spoken Bluetooth turn and phone playback still need hardware verification. [Android setup and limitations](android/README.md)

</details>

## Put Codex on the desk

![Three firmware renders showing a build at 68%, a choice of display settings and an approval that requires a hold](images/showcase/codex.png)

[Codex Studio](docs/CODEX.md) sends progress, choices, images and reactions to a paired Nano. Tap an option to send a choice back. For consent, tap **Deny** or hold **Allow** for 0.8 seconds on the device. The simulator cannot grant approval.

From the repository root, preview a four-step check-in with Python 3.10+.

```sh
python3 scripts/jarvisctl.py codex demo --style iris --preview
```

With a [paired Nano](docs/BUILD.md#pair-the-cli), set `JARVIS_DEVICE_HOST` and omit `--preview` to send the sequence and check each response. The demo leaves the microphone alone and stops if the display is busy.

## Build a Nano

The supported board is the **Waveshare ESP32-S3-Touch-AMOLED-1.75C** with a 466 × 466 AMOLED, 8 MB PSRAM and 32 MB flash. [Check the hardware](docs/HARDWARE.md) and [build requirements](docs/BUILD.md#requirements). Docker supplies ESP-IDF 5.5.6.

```sh
git clone https://github.com/PascalAI2024/JarvisNano.git
cd JarvisNano
./scripts/host-tests.sh
./scripts/build-v5.sh
./scripts/smoke-build.sh
```

> [!IMPORTANT]
> Development firmware uses plaintext HTTP and stores settings in unencrypted NVS. Use an isolated, trusted LAN and revocable keys. Keep the device off the public internet. [Security](SECURITY.md) · [Release checklist, including signed OTA](docs/RELEASE_CHECKLIST.md)

1. [Flash over USB](docs/START_HERE.md#first-usb-flash) with a data cable. On a blank board, try Bluetooth first or configure Wi-Fi and open `http://<device-ip>/` on the same network.
2. [Pair the CLI and unlock the browser](docs/BUILD.md#pair-the-cli). Hold **BOOT** for about two seconds and release to show a one-minute code. Pairing again rotates the credential.
3. [Update over Wi-Fi](docs/BUILD.md#daily-wi-fi-ota--operator-commands) after the first flash. **Keep power connected through the 45-second startup check.**

## Under the glass

| Explore | Read |
| --- | --- |
| Firmware and audio | [Architecture](docs/ARCHITECTURE.md) · [System diagrams](docs/WORKFLOWS.md) · [Protocol](docs/PROTOCOL.md) |
| Graphics and sound | [Firmware preview](docs/reference/glass-preview.md) · [Expression sounds](docs/reference/interface-cues.md#expression-sounds) · [Showcase source](docs/SHOWCASE.md) |
| Hardware and measurements | [Energy and performance study](docs/ENERGY_RESEARCH.md) · [Device evidence](docs/evidence/README.md) · [Enclosure concepts](hardware/enclosure/README.md) |

[Contributing](CONTRIBUTING.md) · [Apache 2.0](LICENSE) · [Notice](NOTICE) · [Third-party credits](THIRD_PARTY_NOTICES.md)
