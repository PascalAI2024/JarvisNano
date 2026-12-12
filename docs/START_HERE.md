# Start with JarvisNano

**[Open the simulator](https://pascalai2024.github.io/JarvisNano/deck/)** · [Explore the showcase](https://pascalai2024.github.io/JarvisNano/) · [Gesture guide](INPUT_MAP.md)

Try a round of **Reef → Open Aquarium**. Tap the tank to feed the fish.
The simulator uses sample data and needs no board, account or API key.

```mermaid
flowchart TD
    Q{"What do you have?"}
    Q -->|Browser| D["Try the simulator"]
    Q -->|New board| U["Flash over USB"]
    Q -->|Running Nano| R{"Choose a connection"}
    U --> R
    R -->|Bluetooth| A["Android · Local AI"]
    R -->|Configured Wi-Fi| W["Codex · Updates"]
```

Already running Gemini Live? Say **“Jarvis, give me a tour.”** [See the nine stops](TOUR.md) or [learn the browser controls](https://pascalai2024.github.io/JarvisNano/deck/#tour).

## First USB flash

1. Check the [board revision](HARDWARE.md). Use the **Waveshare ESP32-S3-Touch-AMOLED-1.75C** with 32 MB flash. Connect a USB-C data cable and close any serial monitor.
2. Start Docker. With Bash and Python 3.10+, run the following commands. Replace the example port with [your board’s port](BUILD.md#3-initial-usb-flash--serial-monitor).

   ```bash
   git clone https://github.com/PascalAI2024/JarvisNano.git && \
   cd JarvisNano && \
   ./scripts/build-v5.sh && ./scripts/smoke-build.sh && \
   PORT=/dev/ttyACM0 NO_BUILD=1 ./scripts/flash-v5.sh
   ```

3. On Home, tap **Apps** and open **Watch**. Swipe sideways to try another dial.

The flash preserves existing settings. A blank board still needs [device-specific Wi-Fi settings](BUILD.md#5-runtime-secrets--release-gates) for network features and a Gemini key for cloud voice. You can try Bluetooth first.

## Android over Bluetooth

1. [Install the app](../android/README.md#install-without-a-cable). On an idle Nano, check for the gold mute ring. If needed, hold the centre to mute.
2. Hold **BOOT** for two seconds and release. While the Wi-Fi code is visible, repeat the hold. After restart, choose **Local AI → Nano over Bluetooth → Connect**. Enter the **new Bluetooth PIN** in Android.
3. Send a reaction from **Studio**. No model required. For questions, [load a local model](../android/README.md#run-the-model) and select **Serve Nano**. A spoken turn on a physical phone still needs verification.

Swipe down on an idle Nano to return to Wi-Fi for Codex and updates.

## Codex and Wi-Fi updates

Try [the Codex demo](CODEX.md#preview-the-cli-demo) from the repository root, even without hardware.

```bash
python3 scripts/jarvisctl.py codex demo --preview
```

For a connected Nano, [pair the CLI](BUILD.md#pair-the-cli) once and set `JARVIS_DEVICE_HOST` in that terminal. Pairing again rotates the token. Use a trusted, isolated LAN because HTTP is unencrypted.

| On a paired Nano | Command |
| --- | --- |
| Send four reactions | `python3 scripts/jarvisctl.py codex demo` |
| Install a fresh build after the smoke check | `python3 scripts/jarvisctl.py ota build/jarvisrobot_v5.bin` |

**Keep power connected** through the restart and roughly 45-second startup check. [Verify the running image](BUILD.md#daily-wi-fi-ota--operator-commands) before unplugging.
