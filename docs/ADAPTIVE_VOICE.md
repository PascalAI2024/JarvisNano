# Adaptive voice

JarvisNano starts in **Auto**. Ordinary conversation and device commands
stay on the fast Gemini 4 Live connection. For a question that benefits
from a second pass, the voice model can ask for a separate, more deliberate
answer. Each accepted request can add latency and **extra provider usage**.

For fast replies only, open the paired Command Deck and choose **Deck →
Voice depth → Fast**. This prevents new consultations for the rest of
this boot. Switch back to **Auto** to allow them again. A restart restores
Auto. If the current session started in Fast, Gemini will see the extra
tool on the next connection. A switch to Fast takes effect immediately,
even when the current session still lists the tool. Both modes use cloud voice. Use privacy mute to pause the microphone.

### Paired controls

Send an authenticated request through the same paired client you use
for [device controls](BUILD.md#pair-the-cli). Both POST requests require
the `X-JarvisNano-Control: 1` header. Changing the preference leaves the
microphone state and current voice connection alone.

| Request | Effect |
| --- | --- |
| `POST /api/voice/depth?mode=fast` | Select Fast only for this boot. |
| `POST /api/voice/depth?mode=auto` | Allow the primary model to ask for a second opinion. |
| `GET /api/cockpit` | Read `voice.consult` to confirm the selection and inspect activity. |

In `voice.consult`, `auto` reports whether consultations are enabled and
`busy` indicates one is in flight. The `attempts`, `successes` and
`failures` counters distinguish starts from completed calls.
`latency_ms` is the moving average described below. Check `wait_ms`
when idle for the remaining policy delay. The separate `voice.setups`
counter tracks primary voice setup acknowledgements. Auto requires
Gemini 4 Live. A firmware build pinned to 3.8 cannot enable it.

## What travels over each connection

| | Primary voice | Optional consultation |
| --- | --- | --- |
| Model | Gemini 4 Live | Gemini 4 Live |
| Thinking | Fast, `thinkingConfig` omitted | `MEDIUM` |
| Input | Normal voice conversation | One standalone text question, at most 480 UTF-8 bytes |
| Tools | Synchronous tools available | No tools |
| Output | Spoken response | Only the output transcription goes back to the primary session |

For example, “Set a timer for ten minutes” can use the ordinary timer
tool. “Two people share one oven. Bread needs 40 minutes at 220 degrees,
then 20 minutes to cool. A tart takes 30 minutes at 180 degrees. The oven
needs ten minutes to change temperature. How should we schedule both for
six?” gives the `second_opinion` tool a self-contained planning question.
Auto permits the call without guaranteeing one for a particular phrase.

The second session gets no microphone stream or automatic copy of the
conversation. The [question filter](../components/jr_tools/src/jr_consult_protocol.c#L37)
rejects common credential markers and URLs containing `://`. It cannot
identify all sensitive information. The question can still contain
details from what you said.

The [consultation client](../components/jr_tools/src/jr_consult.c#L152)
sets a **25-second timeout**. Gemini generates audio, but only its
output transcription goes back to the primary voice. The
[response parser](../components/jr_tools/src/jr_consult_protocol.c#L75)
waits for `interactionStatus: IDLE` so a progress utterance cannot finish
the request early. The [tool instructions](../main/main.c#L578) ask the
primary model to check the answer and respond directly if the call fails.

Google's [Live API thinking guide](https://ai.google.dev/gemini-api/docs/live-api/thinking)
explains why the sessions are separate. Fast mode supports synchronous
tools. Background reasoning requires asynchronous tool declarations and
can produce several utterances before the interaction becomes idle.
Keeping the [primary setup](reference/gemini-live-api-v5.md) fast preserves
the existing tool interface.

## What adapts

The [on-device policy](../components/jr_core/include/jr_core/consult_policy.h)
uses timestamps, completion outcomes and counters. It stores no question
or answer text. The model decides when to ask. The firmware decides whether
to admit the request. [Privacy pause, flip mute and firmware updates](../main/main.c#L818)
block consultations.

- Only one consultation can run at a time. Starts must be at least
  15 seconds apart, with at most three in any rolling ten minutes.
- A successful call taking more than 12 seconds starts a 30-second
  cooldown. A failure starts at 60 seconds. Consecutive slow or failed
  calls double the previous delay, up to five minutes.
- A success within 12 seconds clears the penalty. The rolling limit
  still applies, so the total wait can exceed five minutes.
- Cancellation releases the slot but still spends one attempt. It leaves
  performance measurements and the previous penalty unchanged.

Latency is a moving average in milliseconds. The first completed call
seeds it, and each subsequent completion contributes one quarter of the
new average. The cooldown uses the most recent result and duration.
Neither measure evaluates the accuracy of an answer.

## Research behind the design

| Idea | What JarvisNano does differently |
| --- | --- |
| [RouteLLM](https://arxiv.org/abs/2406.18665) trains routers on preference data to select between stronger and weaker models. | One model runs in two modes. No preference classifier runs on the device. |
| [FrugalGPT](https://arxiv.org/abs/2305.05176) learns cascades of models to balance cost and accuracy. | The device permits a single optional second pass under a fixed attempt budget. It learns no pricing or answer-quality thresholds. |
| [Toolformer](https://arxiv.org/abs/2302.04761) trains a model to decide when to call APIs and how to use their results. | The existing voice model can request a consultation through its tool interface. The firmware performs no model training. |

These papers motivate selective use of extra computation. Their reported
savings and accuracy results do not measure JarvisNano.
