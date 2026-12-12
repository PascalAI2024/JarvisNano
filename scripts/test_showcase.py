"""Offline checks for the public Pages bundle. No renderer or device required."""

import base64
import importlib.util
import re
import runpy
import tempfile
import unittest
import wave
import zipfile
from html.parser import HTMLParser
from pathlib import Path
from unittest.mock import patch
from urllib.parse import unquote, urlsplit


SPEC = importlib.util.spec_from_file_location("showcase", Path(__file__).with_name("build-showcase.py"))
site = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(site)
STUDIO = runpy.run_path(str(Path(__file__).with_name("showcase-studio.py")))


class Landing(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids, self.links = set(), []

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if "id" in attrs:
            self.ids.add(attrs["id"])
        for key in ("href", "src", "poster", "data"):
            if key in attrs:
                self.links.append((tag, attrs[key]))
        if "data-film" in attrs:
            for ext in ("webp", "mp4"):
                self.links.append(("film", f"media/{attrs['data-film']}.{ext}"))


class Showcase(unittest.TestCase):
    def test_public_links_and_on_demand_deck(self):
        files = site.public_files()
        page = Landing()
        html = files["index.html"].read_text(encoding="utf-8")
        page.feed(html)
        css = files["site.css"].read_text(encoding="utf-8")
        js = files["site.js"].read_text(encoding="utf-8")
        page.links.extend(("css", url) for url in re.findall(r"""url\(['"]?([^'")]+)""", css))
        # Gallery names get their media/ prefix at runtime.
        for name in re.findall(r"""['"](?:media/)?([\w.-]+\.\w+)['"]""", js):
            page.links.append(("js", "media/" + name))
        inline = re.findall(r"<script\b[^>]*>(.*?)</script>", html, re.S | re.I)
        self.assertNotRegex(js + "".join(inline), r"""['"`](?:\.?/)?deck(?:/|['"`])""")
        used = {"index.html"}
        for tag, url in page.links:
            parts = urlsplit(url)
            if parts.scheme == "https" and tag == "a":
                continue
            self.assertFalse(parts.scheme or parts.netloc or parts.path.startswith("/"), url)
            path = unquote(parts.path).removeprefix("./") or "index.html"
            if parts.fragment and path == "index.html":
                self.assertIn(parts.fragment, page.ids, url)
            if path == "deck/":
                path += "index.html"
            if path == "deck/index.html":
                self.assertEqual(tag, "a", "the simulator must require deliberate navigation")
            used.add(path)
        self.assertSetEqual(used, set(files) | {"deck/index.html"},
                            "missing link target or unreferenced public file")

    def test_offline_audio(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "offline.zip"
            files = site.public_files()
            site.portable_archive(files, path)
            with zipfile.ZipFile(path) as archive:
                self.assertEqual(set(archive.namelist()), set(files) - {"media/cues.wav"})
                script = archive.read("site.js")
                self.assertNotIn(b"media/cues.wav", script)
                self.assertIn(b"data:audio/wav;base64," +
                              base64.b64encode(files["media/cues.wav"].read_bytes()), script)
            with self.assertRaises(FileExistsError):
                site.portable_archive(files, path)

    def test_expression_slot_order(self):
        js = (site.SITE / "site.js").read_text(encoding="utf-8")

        def names(key):
            values = re.search(rf"const {key}\s*=\s*\[([^]]+)\]", js)[1]
            return re.findall(r"""['"]([a-z]+)['"]""", values.lower())

        ids = [m if s == "cyber" else f"{s}.{m}" for s in names("styles") for m in names("moods")]
        self.assertEqual(ids, STUDIO["expression_ids"]())
        with wave.open(str(site.SITE / "media/cues.wav")) as audio:
            self.assertEqual(audio.getparams()[:4], (1, 2, 16000, len(ids) * STUDIO["SLOT"]))

    def test_only_direct_public_assets(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(site, "SITE", Path(tmp).resolve()):
            pages = ("index.html", "site.js", "site.css")
            for name in (*pages, "notes.txt", "media/a.webp", "media/.hidden.png",
                         "media/local.json", "media/extra.js", "media/private/b.webp"):
                path = site.SITE / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"fixture")
            self.assertEqual(set(site.public_files()), {*pages, "media/a.webp"})
            (site.SITE / "media/a.webp").write_bytes(b"")
            with self.assertRaises(ValueError):
                site.public_files()

    def test_reject_linked_media(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / "private"
            file.write_bytes(b"fixture")
            link = Path(tmp) / "photo.jpg"
            try:
                link.symlink_to(file)
            except OSError as exc:
                if getattr(exc, "winerror", None) != 1314:
                    raise
                # Windows can require elevated privileges to create a symlink.
                with patch.object(Path, "is_symlink", return_value=True), self.assertRaises(ValueError):
                    site.checked_file(file)
                return
            with self.assertRaises(ValueError):
                site.checked_file(link)

    def test_reject_unsafe_destinations_before_rendering(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(site, "render_deck", side_effect=AssertionError):
            folder = Path(tmp).resolve()
            (folder / "keep").write_bytes(b"unchanged")
            for out in (folder, site.SITE / "nested", site.WORK / "nested"):
                with self.subTest(out=out), self.assertRaises(ValueError):
                    site.build(out, None)
            self.assertEqual((folder / "keep").read_bytes(), b"unchanged")

    def test_deck_checks_reject_incomplete_or_live_dashboard(self):
        cues = b'":"UklGR' * 112
        sample = b"<title>Offline preview connect-src 'none' window.fetch=async atob('AGFzbQEAAA" + cues
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "deck.html"
            path.write_bytes(sample)
            site.check_deck(path)
            for bad in (sample[:-1], sample + b"sessionStorage", sample.replace(b"AGFz", b""),
                        sample.replace(b"connect-src", b""), sample.replace(b"window.fetch", b"")):
                path.write_bytes(bad)
                with self.assertRaises(ValueError):
                    site.check_deck(path)


if __name__ == "__main__":
    unittest.main()
