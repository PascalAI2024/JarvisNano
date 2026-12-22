# Let Nano show you around

On a Nano with Wi-Fi and Gemini Live set up, say **“Jarvis, give me a tour.”** If the gold mute ring is on, hold the centre for about a second when you’re ready to speak.

**[Try the browser walkthrough](https://pascalai2024.github.io/JarvisNano/deck/#tour)** · [Gesture map](INPUT_MAP.md) · [Explore 112 expressions](https://pascalai2024.github.io/JarvisNano/#studio)

## Choose a character

1. From **Home**, tap **Apps**, then **Character** at the top of any page. This works with the mic muted.
2. Swipe left or right, or tap the arrows, to preview **Cyber**, **Vintage**, **Clay**, **Nova**, **Ruby**, **Vega** and **Iris**.
3. Tap the face or **Tap to save** to keep it. Swipe down to exit without changing your selection.

![Apps and seven character previews rendered by the Nano firmware](evidence/character-picker.png)

You can also say **“Jarvis, open Character”**, then tap your choice when Talk closes. In the paired Command Deck, go to **Display & voice → Character** and click a portrait to save it directly.

Your character stays with you through Home, mute, Talk and all 16 expressions. Nano remembers it after a restart. Watch dials are a separate setting.

## Talk mode

Cyber is the default character. A gold ring and **Mic muted** mean the microphone is off. Hold the centre to unmute.

Open **Apps → Reef** and ask **“Jarvis, what time is it?”** Once Nano detects speech, the character fills the screen. A quiet, open microphone leaves the fish in view.

| Look for | What it means |
| --- | --- |
| **Listening** | The bars under the smile follow your voice. |
| **Thinking** | Three moving dots appear below the face. |
| **Speaking** | The smile moves with playback. Tap once to interrupt. |
| **Ready** | You have about three seconds to follow up before the reef returns. |

Ask **“Give me a wink”** to see your saved character wink. To try a different style for five seconds, ask **“Give me an Iris wink”**. You can still hold the centre to mute. A consent request or firmware update takes priority.

<details>
<summary>See all 16 Cyber reactions</summary>

![Cyber Talk reactions rendered by the offline firmware preview](evidence/cyber-talk-reactions.png)

| | | | |
| --- | --- | --- | --- |
| Hello | Curious | Thinking | Happy |
| Proud | Oops | Sleepy | Love |
| Listening | Scanning | Wink | Laughing |
| Alert | Working | Success | Party |

</details>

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
| 9 · Home | Ask for a wink. Watch the expression change during Talk. |

The lesson pauses while you practise. It ends when you name another destination, finish, stop or leave it idle for three minutes. Stopping keeps your current view. A tutorial step never starts a Focus session or changes privacy.

## Run the Security Demo

On **Home → Apps**, swipe up to page 4 and physically tap **Security**. The Room counts recent Bluetooth advertisers, not people. Swipe left to switch radios; a volunteer can join the labelled demo Wi-Fi with the key on the glass and open its local page to see what their device reported. Swipe down to return to normal. [What the demo shows and keeps](reference/security-demo.md).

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

For a longer test, run `python scripts/jarvisctl.py doctor --watch 15` and say **“Show me a Cyber wink.”**

- **New voice expression calls** counts requests the Nano recorded during the watch. If it reads zero, **last voice request** may refer to an earlier attempt. A result of `accepted` confirms the Nano accepted the request.
- **Playback** shows underruns and refill waits since boot or the last counter reset. **Receive** separates packet drops from time waiting in the queue. Compare two runs before and after a reply. These totals are sampled at the start of each run.
- **Expression active** describes the first display sample. **Expression seen** covers all samples, including local and Studio animations. A brief cue can fall between samples.

Add `--json` for the total `tools.expression_calls`, the latest voice result `tools.last_expression` and the change `watch.expression_calls_delta`. Missing counters on older firmware show as `?` or JSON `null`.

[See the tool contract](PROTOCOL.md#built-in-voice-tools) · [Connect a computer](CODEX.md)
