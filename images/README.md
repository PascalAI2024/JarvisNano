# JarvisNano images

## Current product showcase

The [showcase](showcase/) holds the [hero illustration](showcase/hero.svg)
for the Waveshare 1.75C project. The waveform, case and lighting are
illustrative.

| Artwork | Source |
| --- | --- |
| [Shade](showcase/shade.png), [Codex](showcase/codex-progress.png), [Reef](showcase/reef.png), [Startup check](showcase/startup.png) | Paired device framebuffer, microphone muted. The demo card uses sample data. |
| [Ten watch faces](showcase/watches.png) | Ten 466 × 466 captures from the paired board in dial order, five per row. The offline preview crops each dial from this sheet. |
| [Expressions](showcase/reactions.gif) | Host renderer with [eight scripted reactions](../components/jr_display/tests/probe/preview/reactions.script) at 16 fps. |
| [Card gallery](showcase/codex.png) | Host renderer with sample cards. |
| [Conversation](showcase/presence.gif), [touch tour](showcase/interactions.gif), [Wi-Fi update](showcase/update.gif) | Host renderer with [scripted inputs](../docs/reference/glass-preview.md). |

Device captures record the RGB565 pixels submitted to the round display.
They show the actual layout but cannot establish panel brightness, colour
accuracy or whether the panel lit. Keep those claims for physical checks.
Label [offline Command Deck](../docs/CODEX.md#try-the-command-deck-offline)
screenshots as previews because they use sample readings.

## Brand assets

Brand assets for JarvisNano. Palette matches [Ingenious Digital](https://ingeniousdigital.com): matte charcoal (#0d1117 / #1a1a1a) + vivid orange neon (#FF5722).

| File | Use | Notes |
| --- | --- | --- |
| [`logo.png`](logo.png) | Primary brand mark | Arc-reactor lens with neon J. Reads at favicon size when cropped tight. |
| [`logo-secondary.png`](logo-secondary.png) | Secondary stamp | Hex-frame JR monogram. Use sparingly — page footers, hardware etch, document watermark. |
| [`wordmark.png`](wordmark.png) | README banner / lockup | Two-line "JARVIS / NANO" with mark on the left, mirrors Ingenious Digital header structure. |
| [`mascot.png`](mascot.png) | Lineup add / hero portrait | Full-body chibi on a glowing orange ring — drops into the IGD 5-mascot lineup as #6 (*The J.A.R.V.I.S. — Voice Companion*). |
| [`mascot-bust.png`](mascot-bust.png) | Avatar | Bust crop with neon J on chest plate. |
| [`hero.png`](hero.png) | Archived enclosure concept | Wide product render with round AMOLED, orange waveform, and glowing under-ring. |
| [`hero-phase2.png`](hero-phase2.png) | Roadmap Phase 2 illustration | Modern smoked-oak cabinet, orange backlit grille, round screen. Anchors the speaker phase. |
| [`exploded-view.png`](exploded-view.png) | Hardware docs | Architectural exploded isometric of the Monolith. |
| [`cross-section.png`](cross-section.png) | Hardware docs | Side-view cutaway showing internal stack. |

## Earlier concepts and source artwork

- [`dashboard/`](dashboard/) — historical XIAO/ESP-Claw dashboard screenshots
  with masked values. The live 1.75C console is embedded from
  `main/diagnostics.html`; do not use these screenshots as current product proof.
- [`igd-rebrand/`](igd-rebrand/) — full source set of the brand-aligned generation pass (mascot variants, 3 logo concepts, 3 product hero variants, full mascot lineup). Keep as masters; the canonical `logo.png` / `wordmark.png` etc. above are copies.
- [`enclosure/`](enclosure/) — 8 enclosure concept renders (4 exploded views + 1 cross-section + 3 Phase-3 hero shots) covering Monolith / Cube / Egg / Radio.
- [`early-concepts/`](early-concepts/) — first-pass non-IGD-aligned renders. Kept for provenance only; don't use in marketing.

## May 2026 artwork provenance

- Logos & mascot: Flux Kontext Max via Kie.ai (`imagine.sh --max --square` / `--portrait`).
- Hero / housing photoreal renders: Flux Kontext Max + Z-Image (`--wide --max` / `--wide --z`).
- Generated 2026-05-01. This credit covers the original branding and
  concept renders only. The showcase SVG and device captures are separate.

## Brand rules

- **Don't** recolor the orange — it must be the IGD signature `#FF5722`.
- **Don't** drop the underlying glow ring on product renders — it's the family signature shared across the IGD mascot lineup.
- **Don't** use the early-concepts/ assets in any public-facing place.
- **Do** pair the wordmark with the hero render in marketing; use `logo.png` solo only when space is tight (favicons, tab icons, etched marks).
