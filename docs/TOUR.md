# Let Nano show you around

On a Nano with Wi-Fi and Gemini Live set up, say **“Jarvis, give me a tour.”** If the gold mute ring is on, hold the centre for about a second when you’re ready to speak.

**[Try the browser walkthrough](https://pascalai2024.github.io/JarvisNano/deck/#tour)** · [Gesture map](INPUT_MAP.md) · [Explore 112 expressions](https://pascalai2024.github.io/JarvisNano/#studio)

## At your pace

Say **next**, **previous**, **repeat** or **stop the tour**. Each step opens a real screen. Try the gesture before moving on. You can always ask **“What can I do here?”** for the screen you’re looking at.

| Stop | Try it |
| --- | --- |
| 1 · Home | Double-tap the centre to return here from the ring. |
| 2 · Apps | Swipe up past Watch, Weather and Reef. |
| 3 · Inbox, Codex, Status | Hold steady, lower the right edge, then level the display. |
| 4 · Focus, Breathe, Controls | Swipe sideways to close the launcher. |
| 5 · Watch | Swipe sideways to change the dial. The new selection sticks. |
| 6 · Weather | Swipe down through the centre to advance one screen. |
| 7 · Nano Reef | Tap to feed. Swipe sideways to change habitat or down to leave. |
| 8 · Controls | Try the left arc for volume or the right for brightness. |
| 9 · Home | Ask for a Cyber wink. Tap the face to dismiss it. |

The lesson pauses while you practise. It ends when you name another destination, finish, stop or leave it idle for three minutes. Stopping keeps your current view. A tutorial step never starts a Focus session or changes privacy.

## Skip to the good bits

| Say | What happens |
| --- | --- |
| “Show me the second page of Apps.” | Opens Inbox, Codex and Status. |
| “Open Codex.” | Shows the Desk screen. A computer supplies the activity. |
| “Put Orrery on my watch.” | Opens Watch and saves the dial. |
| “Open Controls.” | Shows the panel. Nothing changes until you choose a control. |
| “What’s my battery level and how fast is the screen drawing?” | Reads the latest device counters. |

The [browser walkthrough](https://pascalai2024.github.io/JarvisNano/deck/#tour) uses sample data. The spoken tour runs on the Wi-Fi firmware. The Android Bluetooth preview has its own [local controls](../android/README.md).

## If the glass stays put

Dismiss a ringing timer, finish any active session or wait for the current card to close. An update, pairing code or permission request takes priority. Then try the request again.

On a paired computer, run `python scripts/jarvisctl.py doctor --watch 5`. Look for **show_expression yes** and **tour steps 9**. The report also checks frames drawn, panel errors and free memory. It leaves the microphone alone.

[See the tool contract](PROTOCOL.md#built-in-voice-tools) · [Connect a computer](CODEX.md)
