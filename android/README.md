# JarvisNano for Android

Run a small language model on your phone. Tap Nano to ask a favourite question or hold **BOOT** to speak. Nano displays a short reply and the phone keeps the full text on screen. Once the files are installed, Bluetooth local mode works without USB, a Wi-Fi pairing token or a cloud account.

| Try first | What you need |
|---|---|
| **Studio** · Send a message or one of 112 expressions | Bluetooth connection or paired Wi-Fi. No model required. |
| **Local AI** · Ask a question on the phone | One compatible `.litertlm` model. Nano can stay off. |
| **Serve Nano** · Tap for a shortcut | Bluetooth connection and a loaded model. Add the speech pack for push-to-talk. |
| **Cockpit** · See network, voice and display readings | Nano in its normal Wi-Fi mode on a trusted local network. |

**Verification · 12 December 2026.** An Android 15 (API 35) emulator imported Qwen3-0.6B and the Vosk pack. Qwen answered a capital-city question locally. Pairing with a physical phone, a spoken Bluetooth turn and playback on the phone still need hardware verification.

## Install without a cable

Use a trusted APK built from this project on a 64-bit Android phone (Android 9 or later). Transfer the APK to the phone, open it in Files and follow the installation prompt. If Android asks for permission to install from that source, revoke the permission afterwards. No USB debugging is needed. Nano must already be running [firmware with Android local mode](../docs/PROTOCOL.md#android-local-mode).

To build the debug APK yourself, install Android SDK 36 and JDK 17, then run from the repository root.

```sh
cd android
./gradlew :app:testDebugUnitTest :app:assembleDebug
```

On Windows use `.\gradlew.bat` in place of `./gradlew`. The APK is in `android/app/build/outputs/apk/debug/app-debug.apk`.

## Pair over Bluetooth

1. Finish timers, the stopwatch, desk sessions and pending cards. Let any firmware update and startup check finish. On Home, check for the gold mute ring. If needed, hold the inner glass for about a second to mute. Turning Nano face down alone is insufficient.
2. Hold **BOOT** for **two seconds**, then release. The first code is for Wi-Fi. Leave that screen open.
3. While the code is visible, **hold BOOT for another two seconds and release**. Nano restarts into `PAIR IN LOCAL AI`. Each hold must be shorter than five seconds.
4. On the phone, turn on Bluetooth. Open **Local AI → Nano over Bluetooth → Connect**. Allow Nearby devices on Android 12 or later, or location access for BLE scanning on older Android versions.
5. Look at the intended Nano. Enter the **new six-digit Bluetooth PIN** from its display in Android’s pairing dialog. Cancel if that Nano shows no PIN. The app connects to the first matching advertisement, so pair in a trusted location.

Open **Studio**, choose an expression, add an optional caption of up to 32 characters and tap **Send**. A successful connection enables Studio immediately. Answering questions needs a separate opt-in.

## Run the model

1. Download [Qwen3-0.6B int4 from LiteRT Community](https://huggingface.co/litert-community/Qwen3-0.6B-int4/tree/01d8620f3233a158edc2aa2c84f5d5e3fa0c02c0). Choose `qwen3_0.6b_nothink_q4_block32_ekv1280.litertlm` (347,251,840 bytes). Check the publisher and licence. The tested file’s SHA-256 is `2df6821ec12702dafd33915e7a1a1adc7c4b053f3672fd9555dfaf3a114c4139`.
2. In **Local AI → Model**, tap **Import model** and select that file. Leave space for a private copy and the engine cache. Choose **CPU → Load**. GPU support varies by phone and driver.
3. In **Ask on this phone**, enter “What is the capital of France?” and tap **Ask**. Try **Listen** if the phone has an offline English voice installed.
4. For speech, download the original [Vosk small US English 0.15 ZIP](https://alphacephei.com/vosk/models/vosk-model-small-en-us-0.15.zip). Leave it zipped. Under **Offline speech**, tap **Import speech pack**. The app checks the archive’s SHA-256 before extraction and requires 160 MiB free.

The [model engine](app/src/main/kotlin/com/ingeniousdigital/jarvisnano/llm/README.md) handles one question at a time, each with a fresh conversation. Keep prompts under 1,408 UTF-8 bytes. The app allows up to 256 output tokens on the phone and 96 for a Nano request. **Stop** cancels work. **Clear** clears the visible exchange. **Unload** releases model memory before replacement or removal. Removing the app’s copy leaves the downloaded file intact. After a process restart, load the installed model again.

## Ask from Nano

Keep the app open. Under **Nano over Bluetooth**, set a **Tap shortcut** such as “Give me a five-word idea for a break.” Tap **Serve Nano** for this connection. Turn on **Read replies on phone** for optional offline speech through the phone speaker.

- **Tap** the idle glass to run the shortcut. If a card is showing, the first tap dismisses it.
- **Speak** when Nano shows `HOLD BOOT TO TALK`. Press BOOT, wait about 350 ms for `RELEASE TO SEND`, then speak while holding it. Release to send. Nano stops and sends at eight seconds even if you keep holding. Release before starting another turn.
- **Read** up to 48 displayable characters on Nano. The full answer appears on the phone. Wait for one answer before starting the next.

Only a fresh physical BOOT hold can open Nano’s microphone in this mode. Nano mutes again before transferring the clip. Turning it face down, losing valid orientation readings or losing the authenticated link aborts capture or transfer. The app uses Nano’s audio without requesting the phone microphone. Failed turns stay local. No recording is forwarded to Gemini.

## Stop or reconnect

**Stop serving** disables questions and leaves Studio connected. **Disconnect** ends the Bluetooth link. Each new connection requires pairing and a fresh **Serve Nano**. Swipe down on Nano while idle to restart in Wi-Fi mode. Without a connected phone, Nano also returns to Wi-Fi after two minutes of inactivity.

| Symptom | What to check |
|---|---|
| `MUTE BEFORE LOCAL` or `FINISH TASKS FIRST` | Confirm manual mute, clear active tasks and retry once the update check has ended. |
| No PIN or scan timed out | Check for `PAIR IN LOCAL AI`, Bluetooth and scan permission. Tap **Connect** again. If Nano returned to Wi-Fi, repeat the two holds. |
| `TAP FOR SHORTCUT` only | Check the speech pack. Stop serving and serve again. Voice requires Nano audio and an ATT MTU of at least 137. A smaller connection still supports text. |
| `TRY AGAIN` or `CHECK PHONE` | Keep Nano face up, check the phone for an error and repeat the question. A clip shorter than about 0.2 seconds is discarded. |
| Cockpit offline | Expected in Bluetooth mode. Wi-Fi, HTTP, OTA, wake-word listening and Gemini are unavailable during that boot. |

## Optional Wi-Fi pairing

Use only an isolated, trusted WLAN. [Nano’s HTTP control plane](../docs/PROTOCOL.md#discovery-authentication--transport-boundary) uses plaintext. Find the device IP in your router’s DHCP list. Under **Settings → Pair Nano**, enter the host and an existing token or use the first BOOT hold’s Wi-Fi code within 60 seconds. Rotating the token invalidates other clients.

A paired phone can choose **Switch muted Nano via Wi-Fi** instead of the two holds. Wait for the restart and complete Bluetooth pairing as above. The request cannot unmute Nano or authorise recording. See the [Bluetooth wire protocol](app/src/main/kotlin/com/ingeniousdigital/jarvisnano/ble/README.md) for packet formats and recovery.
