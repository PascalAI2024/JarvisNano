# JarvisNano showcase

[Explore the site](https://pascalai2024.github.io/JarvisNano/) · [Take the guided tour](https://pascalai2024.github.io/JarvisNano/deck/#tour) · [Compare bench results](https://pascalai2024.github.io/JarvisNano/#lab)

The landing page lives in [showcase](../showcase/). Its `./deck/` link opens
the full offline Command Deck with sample readings, a five-stop walkthrough, four scene tours, the
interactive Reef and 112 expression sounds. The deck is about 30 MB. Visitors
only need that download when they open the demo. No Nano, pairing key or API
account is needed.

## Try the seven characters

Open the [offline Command Deck](https://pascalai2024.github.io/JarvisNano/deck/).
Under **Display & voice**, choose **Jarvis** in the **Ring screen** row.
Tap any **Character** portrait to see its muted Home screen in the mirror.
The demo uses recorded firmware frames. Reloading resets the selection.
On [your own Nano](TOUR.md#choose-a-character), the selection survives restarts.

## Preview a page change

From the repository root, use Python 3.10+ and a trusted HTML file made by
[`preview-deck.py`](../scripts/preview-deck.py) with WebAssembly and cues.

```sh
python scripts/build-showcase.py --deck .build_logs/Command-Deck.html
python -m http.server 8000 --bind 127.0.0.1 --directory .build_logs/showcase
```

Open [the local site](http://127.0.0.1:8000/) and follow the deck link.
In Studio, select an expression and preview its sound. In Reef, choose
**Open Aquarium** and tap inside the tank to feed the fish. The demo handles
device requests locally.

The builder requires a new or empty destination. Pass `--out .build_logs/site-2`
to keep an earlier build and serve that new directory instead. Only serve the
staged site. The rest of the checkout can contain private material.

## Share a portable copy

To try the whole site without a server, add `--archive JarvisNano-Showcase.zip` to
the build command and choose a fresh output directory. Extract the ZIP and
open `index.html`. The archive embeds the audio in the script so local file
restrictions do not break the sound button. The hosted page downloads the
audio only after a visitor enables it. The smaller, single-file demo is
available separately at `deck/index.html`.

## Build from source

The following commands match the Ubuntu 24.04 workflow. They assume Docker
is running. Node is used for the final checks.

```sh
sudo apt-get update
sudo apt-get install -y clang-18 lld-18 python3-numpy python3-pil
export PATH="/usr/lib/llvm-18/bin:$PATH"
docker build -t jarvisnano-hosttests - < scripts/host-tests.Dockerfile
/usr/bin/python3 scripts/build-showcase.py --out .build_logs/site-fresh
node --check .build_logs/site-fresh/site.js
node scripts/check-dashboard-js.mjs .build_logs/site-fresh/deck/index.html
```

The Docker image compiles [the cue renderer](../host/render_cues.c) and the
[glass preview](reference/glass-preview.md). The preview builder compiles the
aquarium with Clang and `wasm-ld`, renders the scenes, adds the watch captures
and tour GIFs from `images/showcase/`, and embeds the 112 named WAVs. Raw
frames, binaries and audio intermediates stay in `.build_logs/showcase-work/`.
This path needs neither ESP-IDF nor a device.

## Public files

Keep links relative so the site also works under a repository subpath. Review
all media for private information, including metadata, before adding it.

| Source | Staged path |
| --- | --- |
| `showcase/index.html`, `site.css`, `site.js` | Site root |
| Direct files in `showcase/media/` | `media/` |
| Offline Command Deck | `deck/index.html` |

Media names start with a letter or digit and can contain letters, digits,
dots, hyphens and underscores. The allowed extensions are `.webp`, `.wav`,
`.mp4`, `.png`, `.svg`, `.woff2` and `.jpg`. Every matching file is public,
including assets selected dynamically. The builder skips nested directories
and rejects links for public inputs. Its deck checks catch accidental use of
the live dashboard. They do not establish the safety of arbitrary HTML.

## Publish deliberately

1. In **Settings → Pages**, select **GitHub Actions** as the publishing source.
   Restrict the `github-pages` environment to the default branch. See
   [GitHub’s custom Pages workflow guide](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages).
2. Open **Actions → Showcase → Run workflow**. Select the default branch and
   check **Publish to GitHub Pages**. Leaving it clear runs validation only.
3. Follow the deployment URL in the successful run and check the landing page,
   media and `./deck/` on the published site.

The [workflow](../.github/workflows/showcase.yml) builds the deck from source
on relevant pull requests and manual runs. Upload and deployment both require
an explicit publishing run on the default branch. Only the separate deployment
job receives Pages and OIDC write permissions. It uses the staged artifact
without checking out or running project code.
