#!/usr/bin/env python3
"""Exercise delayed DMA completions and graphics decoder allocation failures."""
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile


patch = runpy.run_path(str(Path(__file__).with_name("patch-v5-managed.py")))
stage = patch["STAGE_EDITS"]
reuse = patch["REUSE_EDITS"]
pipe = patch["PIPE_EDITS"]
wake = patch["WAKE_EDITS"]

# A minimal strip loop for a fresh checkout without IDF managed dependencies.
# Use the patcher's actual wait, submit and drain code in both paths.
fixture = pipe[2][2] + """
static unsigned gfx_render_part_area(gfx_disp_t *disp, gfx_area_t *area,
                                     unsigned idx, unsigned start)
{
    unsigned n = 0;
    int x1 = area->x1, x2 = area->x2 + 1;
    gfx_disp_flush_cb_t flush_cb = disp->flush_cb;
    for (int y1 = area->y1, y2; y1 <= area->y2; y1 = y2) {
        uint16_t *buf_act = disp->buf_act;
        y2 = y1 + disp->buf_pixels / (x2 - x1);
        if (y2 > area->y2 + 1) y2 = area->y2 + 1;
""" + stage[3][1] + pipe[4][2] + """
            if (disp->buf2) disp->buf_act = buf_act == disp->buf1 ? disp->buf2 : disp->buf1;
        }
        ++n;
    }
    return n;
}
unsigned gfx_render_dirty_areas(gfx_disp_t *disp)
{
""" + stage[4][1] + """
    for (unsigned i = 0; i < disp->dirty_count; ++i) {
        gfx_area_t *area = disp->dirty_areas + i;
""" + pipe[5][2] + "}\n"

header = r"""
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
typedef struct { int x1, y1, x2, y2; } gfx_area_t;
typedef struct gfx_disp gfx_disp_t;
typedef void (*gfx_disp_flush_cb_t)(gfx_disp_t *, int, int, int, int, void *);
struct gfx_disp {
    uint32_t h_res, v_res, buf_pixels, flush_sent, flush_done, dirty_count;
    struct { bool swap; } flags;
    struct { uint16_t full; } bg_color;
    uint16_t *buf1, *buf2, *buf_act;
    bool area_merged[2];
    gfx_area_t dirty_areas[2];
#include "gfx_disp_priv.h"
};
typedef struct {
    gfx_disp_flush_cb_t flush_cb;
#include "gfx_disp.h"
static void init(gfx_disp_t *new_disp, const gfx_disp_config_t *cfg)
{
#include "gfx_disp.c"
}
static unsigned fills, draws, stages, probes, reuse_checks, sends, waits;
static bool selected, cached, missed_wake;
static void *previous;
#define ESP_LOGD(tag, ...) do { if (0) printf(__VA_ARGS__); } while (0)
#define ESP_LOGE ESP_LOGD
#define WAIT_FLUSH_DONE 1U
#define pdMS_TO_TICKS(ms) ((ms) / 10U)
#define xEventGroupWaitBits(group, bits, clear, all, ticks) wait_for_dma(disp, ticks)
static unsigned wait_for_dma(gfx_disp_t *d, unsigned ticks)
{
    assert(ticks == 6U && waits < sends * (missed_wake ? 3U : 1U));
    ++waits;
    if (missed_wake) {
        if (waits % 3U == 1U) return WAIT_FLUSH_DONE;  // stale bit, DMA still busy
        if (waits % 3U == 2U) return 0;                // timeout, still busy
        ++d->flush_done;                               // completion, wake lost
        return 0;
    }
    ++d->flush_done;
    return WAIT_FLUSH_DONE;
}
static void gfx_sw_blend_fill(uint16_t *pixels, uint16_t color, unsigned n)
{
    ++fills;
    pixels[0] = color;
}
static void gfx_render_draw_child_objects(gfx_disp_t *d, int x1, int y1,
                                          int x2, int y2, uint16_t *pixels)
{
    assert(++draws == fills && pixels[0] == 0);
    if (selected) assert(x1 == 0 && x2 == 466 && d->render_pass == GFX_PASS_STAGE);
    pixels[0] = y1 + 1;
}
static bool probe(gfx_disp_t *d, int y1, int y2, void *pixels)
{
    assert(!sends && !waits && d->flush_done == d->flush_sent);
    if (!pixels) {
        assert(!draws && !probes && !y1 && !y2);
        ++probes;
        return selected;
    }
    assert(pixels == d->buf1 && *(uint16_t *)pixels == y1 + 1);
    assert(y1 == (int)stages * 12 && y2 == (stages == 38 ? 466 : y1 + 12));
    assert(++stages == draws);
    return false;  // A strip's return value must never abort a frame.
}
static bool reuse_frame(void)
{
    assert(selected && probes == 1 && !reuse_checks);
    assert(!stages && !fills && !draws && !sends && !waits);
    ++reuse_checks;
    return cached;
}
static void submit(gfx_disp_t *d, int x1, int y1, int x2, int y2, void *pixels)
{
    assert(d->flush_sent - d->flush_done == (unsigned)(d->buf2 && sends));
    if (d->buf2) assert(previous != pixels);
    previous = pixels;
    if (selected) {
        assert(d->render_pass == GFX_PASS_PRESENT);
        assert(stages == (cached ? 0 : 39) && draws == stages && fills == stages);
        if (cached) assert(reuse_checks == 1);
        assert(x1 == 0 && x2 == 466 && y1 == (int)sends * 12);
        assert(y2 == (sends == 38 ? 466 : y1 + 12));
    } else {
        assert(d->render_pass == GFX_PASS_NORMAL && draws == sends + 1);
        assert(x1 == (sends ? 50 : 2) && x2 == x1 + 4);
    }
    ++sends;
}
"""
cases = r"""
int main(void)
{
    uint16_t a[466*12], b[466*12];
    for (int trial = 0; trial < 4; ++trial) {
        bool two = trial & 1;
        missed_wake = trial >= 2;
        for (int mode = 0; mode < 6; ++mode) {
            selected = mode >= 2;
            cached = mode == 5;
            previous = NULL;
            probes = reuse_checks = stages = draws = fills = sends = waits = 0;
            gfx_disp_t d = {
                .h_res = 466, .v_res = 466, .buf_pixels = 466*12,
                .buf1 = a, .buf2 = two ? b : NULL, .buf_act = a,
                .dirty_count = mode == 3 ? 0 : 2,
                .dirty_areas = {{2,5,5,10},{50,60,53,90}},
                .flush_sent = UINT32_MAX-1, .flush_done = UINT32_MAX-1,
            };
            gfx_disp_config_t cfg = {
                .stage_cb = mode ? probe : NULL, .flush_cb = submit,
                .reuse_cb = mode == 2 ? NULL : reuse_frame,
            };
            init(&d, &cfg);
            unsigned expected = mode == 3 ? 0 : selected ? 39 : 2;
            assert(gfx_render_dirty_areas(&d) == expected);
            assert(probes == (unsigned)(mode && d.dirty_count));
            assert(reuse_checks == (unsigned)(mode >= 4));
            assert(stages == (selected && !cached ? expected : 0));
            assert(draws == (cached ? 0 : expected) && fills == draws);
            assert(sends == expected && waits == expected * (missed_wake ? 3U : 1U));
            assert(d.render_pass == GFX_PASS_NORMAL && d.flush_sent == d.flush_done);
        }
    }
}
"""

def apply_staging(directory, groups=(("WAKE", wake), ("STAGE", stage), ("REUSE", reuse))):
    """Upgrade a temporary tree and verify an idempotent second application."""
    changed, missing = [], []
    for check in (False, False, True):
        for name, group in groups:
            edits = [(directory / path.name, old, new) for path, old, new in group]
            patch["patch_group"](patch[name + "_MARKER"], edits, name, check, changed, missing)
        if not check:
            assert len(changed) == len(set(changed))
    assert not missing
    return changed


def test_parser(work, compiler):
    """Inject failures into the same parser and rebind edits used on device."""
    edits = patch["EAF_EDITS"]
    for path, old, new in edits:
        # Test the original anchor even if a local build already patched it.
        text = path.read_text().replace(new, old) if path.is_file() else old
        (work / path.name).write_text(text)
    assert apply_staging(work, (("EAF", edits),)) == ["EAF"]
    for path, _, new in edits:
        assert (work / path.name).read_text().count(new) == 1
    display = (patch["ROOT"] / "components/jr_display/src/jr_display.c").read_text()
    gate = display.split("bool decay_due =", 1)[1].split("if (", 1)[1].split(") {", 1)[0]
    source = r"""
#include <assert.h>
#include <stdbool.h>
#include <string.h>
typedef int esp_err_t, eaf_frame_entry_t;
typedef int *eaf_format_handle_t;
typedef struct { int width; } eaf_header_t;
typedef struct {
    bool is_playing;
    struct { eaf_header_t header; const void *frame_data; size_t frame_size; } frame;
    eaf_format_handle_t file_desc;
} animation_t;
enum { ESP_FAIL = -1, ESP_OK = 0, ESP_ERR_NO_MEM = 1 };
static int mode, entry, old, invalidations, releases;
#define ESP_LOGE(...) ((void)0)
#define ESP_GOTO_ON_FALSE(cond, code, label, ...) do { if (!(cond)) { ret = code; goto label; } } while (0)
#define gfx_anim_stop(obj) ((obj)->is_playing = false)
#define gfx_obj_invalidate(obj) (++invalidations)
#define eaf_free_header(header) (++releases)
#define malloc(n) (mode == 1 ? NULL : &entry)
static esp_err_t eaf_init(const void *src, size_t len, eaf_format_handle_t *out)
{
    assert(*out == NULL);
    if (mode == 0) return ESP_ERR_NO_MEM;  // setup failed without writing the handle
    if (mode == 2) return ESP_OK;          // missing handle still fails closed
    int ret;
    eaf_frame_entry_t *entries;
""" + edits[0][2] + """
    *out = entries;
    return ESP_OK;
err:
    return ret;
}
static esp_err_t bind(animation_t *obj, const void *src_data, size_t src_len)
{
    animation_t *anim = obj;
""" + edits[1][2] + """
    anim->file_desc = new_desc;
    return ESP_OK;
}
static bool retry(bool changed, bool decay_due, unsigned now_ms)
{
    struct { unsigned apply_retry_gate_ms; } state = {500}, *ctx = &state;
    return """ + gate + """;
}
int main(void)
{
    animation_t a = {true, {{466}, &old, 11}, &old};
    for (mode = 0; mode < 3; ++mode) {
        assert(bind(&a, &entry, 1) == (mode == 2 ? ESP_FAIL : ESP_ERR_NO_MEM));
        assert(a.is_playing && a.file_desc == &old && a.frame.frame_data == &old);
        assert(a.frame.frame_size == 11 && a.frame.header.width == 466);
        assert(!invalidations && !releases);
    }
    assert(bind(&a, &entry, 1) == ESP_OK && a.file_desc == &entry);
    assert(!a.is_playing && !a.frame.frame_data && !a.frame.frame_size);
    assert(invalidations == 1 && releases == 1);
    for (int bits = 0; bits < 4; ++bits) {
        assert(!retry(bits & 1, bits & 2, 499));
        assert(retry(bits & 1, bits & 2, 500) == (bits != 0));
    }
}
"""
    (work / "parser.c").write_text(source)
    subprocess.run([compiler, "-std=c11", "-Wall", "-Werror", "parser.c", "-o", "parser"],
                   cwd=work, check=True)
    subprocess.run([str(work / "parser")], cwd=work, check=True)
    print("gfx parser passed (3 failures, recovery, 8 retry checks)")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        for path, old, _ in stage[:3]:
            (work / path.name).write_text(old)
        render = work / "gfx_render.c"
        render.write_text(fixture)
        assert apply_staging(work) == ["WAKE", "STAGE", "REUSE"]
        sources = [render.read_text()]
        # Independently simulate upgrading an installed pre-reuse version.
        upgrade = work / "upgrade"
        upgrade.mkdir()
        for path, old, new in reuse:
            original = (work / path.name).read_text()
            (upgrade / path.name).write_text(original.replace(new, old))
        assert apply_staging(upgrade) == ["REUSE"]
        # Existing pipelined, staged checkouts also need the new wake bound.
        for path, old, new in wake:
            original = (work / path.name).read_text()
            (upgrade / path.name).write_text(original.replace(new, old))
        assert apply_staging(upgrade) == ["WAKE"]
        for path, _, _ in reuse:
            assert (upgrade / path.name).read_text() == (work / path.name).read_text()
        managed = patch["GFX_SRC"] / render.name
        if managed.is_file() and patch["PIPE_MARKER"] in managed.read_text():
            # Copy, never patch, the developer's managed checkout.
            for path, _, _ in reuse:
                shutil.copyfile(path, upgrade / path.name)
            apply_staging(upgrade)
            vendor = (upgrade / render.name).read_text()
            start = vendor.index("static void gfx_render_wait_flush")
            end = vendor.index("\n}", vendor.index("uint32_t gfx_render_dirty_areas(")) + 2
            sources.append(vendor[start:end])
        compiler = shutil.which("cc") or "gcc"
        for source in sources:
            (work / "test.c").write_text(header + source + cases)
            subprocess.run([compiler, "-std=c11", "-Wall", "-Werror", "test.c", "-o", "test"],
                           cwd=work, check=True)
            subprocess.run([str(work / "test")], cwd=work, check=True)
        print(f"gfx stage passed ({len(sources) * 24} checks)")
        test_parser(work, compiler)
