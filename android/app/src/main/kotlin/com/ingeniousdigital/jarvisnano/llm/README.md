# Phone inference

The Android companion runs one text model locally through
[LiteRT-LM for Android](https://developers.google.com/edge/litert-lm/android).
Weights are supplied by the user. A small starting point is the
[Qwen3 0.6B no-thinking int4 model](https://huggingface.co/litert-community/Qwen3-0.6B-int4/tree/01d8620f3233a158edc2aa2c84f5d5e3fa0c02c0).
Choose a compatible `.litertlm` file from a trusted publisher. Check its
licence and digest before importing. Header checks alone cannot establish
trust.

Import copies the selected file into private, backup-excluded app storage.
The phone needs space for the new copy alongside the previous weights,
plus working space for the engine cache. Interrupted copies leave the previous
installation intact. Unload frees native memory. Remove deletes the private
copy and cache, leaving the original document alone.

Use one `PhoneLlm` instance for both the UI and the paired server. Load
explicitly, starting on CPU. GPU support varies by phone, driver and model.
A failed GPU load leaves the engine unloaded so the user can choose CPU.
There is no cloud fallback.

Each request gets a fresh, text-only conversation. The engine accepts one
request at a time. Overlapping requests return `BUSY`. Cancel the collector
to stop native decoding. The input limit is 1,408 UTF-8 bytes and the output
limit is 512 tokens, with 256 by default. A model with a smaller context may
need shorter prompts. The caller chooses which text is sent to the engine
and where to display or forward the reply.
