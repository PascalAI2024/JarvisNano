#!/usr/bin/env python3
"""Apply required, idempotent fixes to v5 managed ESP-IDF components."""

from __future__ import annotations

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WS_CLIENT = (
    ROOT
    / "managed_components"
    / "espressif__esp_websocket_client"
    / "esp_websocket_client.c"
)
BACKPRESSURE_MARKER = "JarvisNano v5: transient TCP would-block"
BACKPRESSURE_ANCHOR = "        if (wlen < 0 || (wlen == 0 && need_write != 0)) {\n"
BACKPRESSURE_INSERT = f"""        /* {BACKPRESSURE_MARKER} at frame start is not fatal. Nothing from this
         * frame reached the wire, so return backpressure without aborting the
         * live socket. A real error or mid-frame stall remains fatal below. */
        if (wlen == 0 && widx == 0 && need_write != 0) {{
            ret = 0;
            esp_websocket_free_buf(client, true);
            goto unlock_and_return;
}}
"""

SETUP_MARKER = "JarvisNano v5: cooperative setup fragments"
SETUP_API = """int esp_websocket_client_try_send_text_fragment(esp_websocket_client_handle_t client,
                                                const char *data, int len, bool first)"""
SETUP_SEND = f"""/* {SETUP_MARKER}. One nonblocking TLS write for a masked fragment.
 * Do not use esp_transport_ws_send_raw here: its separate header/payload
 * writes can report zero after the header has already gone out. */
{SETUP_API}
{{
#ifdef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
    if (xSemaphoreTakeRecursive(client->tx_lock, 0) != pdPASS) {{
        return 0;
    }}
#endif
    if (xSemaphoreTakeRecursive(client->lock, 0) != pdPASS) {{
#ifdef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
        xSemaphoreGiveRecursive(client->tx_lock);
#endif
        return 0;
    }}

    int ret = -1;
    if (!esp_websocket_client_is_connected(client)) {{
        goto unlock;
    }}

    /* Use the owned TLS transport without touching the WS receive state. */
    esp_transport_handle_t tls = esp_transport_list_get_transport(client->transport_list, "_ssl");
    if (tls == NULL) {{
        goto unlock;
    }}
    ret = esp_transport_poll_write(tls, 0);
    if (ret <= 0) {{
        goto unlock;
    }}

    ret = -1;
    if (esp_websocket_new_buf(client, true) != ESP_OK) {{
        goto unlock;
    }}
    /* Reuse the 4 KiB TX buffer; reserve up to 8 bytes for length and mask. */
    int capacity = client->buffer_size - 8;
    int payload = len < capacity ? len : capacity;
    uint8_t *wire = (uint8_t *)client->tx_buffer;
    wire[0] = (first ? WS_TRANSPORT_OPCODES_TEXT : WS_TRANSPORT_OPCODES_CONT) |
              (payload == len ? WS_TRANSPORT_OPCODES_FIN : 0);
    int header = 2;
    if (payload < 126) {{
        wire[1] = 0x80 | payload;
    }} else {{
        wire[1] = 0x80 | 126;
        wire[2] = payload >> 8;
        wire[3] = payload;
        header = 4;
    }}
    uint8_t *mask = wire + header;
    esp_fill_random(mask, 4);
    header += 4;
    for (int i = 0; i < payload; ++i) {{
        wire[header + i] = (uint8_t)data[i] ^ mask[i & 3];
    }}

    /* A zero select timeout alone does not bound a blocking TLS socket.
     * Both locks exclude reads, control writes, and close during this write. */
    int fd = esp_transport_get_socket(tls);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0) {{
        int size = header + payload;
        int sent = esp_transport_write(tls, (const char *)wire, size, 0);
        if (fcntl(fd, F_SETFL, flags) == 0 && sent == size) {{
            ret = payload;
        }}
    }}
    esp_websocket_free_buf(client, true);

unlock:
    xSemaphoreGiveRecursive(client->lock);
#ifdef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
    xSemaphoreGiveRecursive(client->tx_lock);
#endif
    return ret;
}}

"""

SETUP_API_ANCHOR = ("int esp_websocket_client_send_text(esp_websocket_client_handle_t client, "
                    "const char *data, int len, TickType_t timeout)")
SETUP_EDITS = (
    (WS_CLIENT, "#include <errno.h>\n",
     "#include <errno.h>\n#include <fcntl.h>\n#include \"esp_random.h\"\n"),
    (WS_CLIENT, SETUP_API_ANCHOR + "\n", SETUP_SEND + SETUP_API_ANCHOR + "\n"),
    (WS_CLIENT.parent / "include/esp_websocket_client.h", SETUP_API_ANCHOR + ";\n",
     SETUP_API_ANCHOR + f";\n\n/* {SETUP_MARKER}: WSS only. Returns payload bytes, "
     "zero before any write, or -1 to close. */\n" + SETUP_API + ";\n"),
)


TASK_MARKER = "JarvisNano v5: PSRAM websocket task stack"
TASK_INCLUDE_ANCHOR = '#include "freertos/task.h"\n'
TASK_INCLUDE_INSERT = '''#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
'''
TASK_DELETE_ANCHOR = "    vTaskDelete(NULL);\n}\n\nesp_err_t esp_websocket_client_start"
TASK_DELETE_INSERT = """#if defined(CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION) && \\
    CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION && \\
    defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM) && \\
    CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && defined(CONFIG_SPIRAM) && \\
    CONFIG_SPIRAM && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && \\
    CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    vTaskDeleteWithCaps(NULL);
#else
    vTaskDelete(NULL);
#endif
}

esp_err_t esp_websocket_client_start"""
TASK_CREATE_ANCHOR = """    if (xTaskCreatePinnedToCore(esp_websocket_client_task, client->config->task_name ? client->config->task_name : "websocket_task",
                                client->config->task_stack, client, client->config->task_prio, &client->task_handle, client->config->task_core_id) != pdTRUE) {
        ESP_LOGE(TAG, "Error create websocket task");
        xEventGroupSetBits(client->status_bits, STOPPED_BIT);
        return ESP_FAIL;
    }
"""
TASK_CREATE_INSERT = f"""    /* {TASK_MARKER}. This worker is never used by an ISR or DMA and
     * otherwise competes with the internal-only voice owner, codec DMA, and
     * hardware AES for one late contiguous allocation. */
    BaseType_t task_created;
#if defined(CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION) && \\
    CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION && \\
    defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM) && \\
    CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && defined(CONFIG_SPIRAM) && \\
    CONFIG_SPIRAM && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && \\
    CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    task_created = xTaskCreatePinnedToCoreWithCaps(
        esp_websocket_client_task,
        client->config->task_name ? client->config->task_name : "websocket_task",
        client->config->task_stack, client, client->config->task_prio,
        &client->task_handle, client->config->task_core_id,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    task_created = xTaskCreatePinnedToCore(
        esp_websocket_client_task,
        client->config->task_name ? client->config->task_name : "websocket_task",
        client->config->task_stack, client, client->config->task_prio,
        &client->task_handle, client->config->task_core_id);
#endif
    if (task_created != pdTRUE) {{
        ESP_LOGE(TAG, "Error create websocket task");
        xEventGroupSetBits(client->status_bits, STOPPED_BIT);
        return ESP_FAIL;
    }}
"""


GFX_ANIM = (
    ROOT
    / "managed_components"
    / "espressif2022__esp_emote_gfx"
    / "src"
    / "widget"
    / "gfx_anim.c"
)
PALETTE_MARKER = "JarvisNano v5: palette PSRAM fallback"
PALETTE_ANCHOR = (
    "        anim->frame.color_palette = (uint32_t *)heap_caps_malloc("
    "palette_size * sizeof(uint32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);\n"
)
PALETTE_INSERT = f"""        anim->frame.color_palette = (uint32_t *)heap_caps_malloc(palette_size * sizeof(uint32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        /* {PALETTE_MARKER}. Internal RAM is the scarce pool on this build
         * (WakeNet scratch joined the budget); a <=1 KB palette reads fine
         * through the cache from PSRAM, while a failed alloc here drops every
         * subsequent frame of the face. */
        if (anim->frame.color_palette == NULL) {{
            anim->frame.color_palette = (uint32_t *)heap_caps_malloc(palette_size * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }}
"""

FRAME_RETRY_MARKER = "JarvisNano v5: retry an unprepared animation frame"
FRAME_RETRY_ANCHOR = "        gfx_anim_prepare_frame(obj);\n"
FRAME_RETRY_INSERT = f"""        /* {FRAME_RETRY_MARKER}. A transient allocation or parser
         * failure must not advance a one-shot past its only frame. Retry on
         * the next timer tick without publishing completion or dirty pixels. */
        if (gfx_anim_prepare_frame(obj) != ESP_OK) {{
            return;
        }}
"""


def apply_frame_retry(source: str) -> str:
    """Patch the pinned playback callback, rejecting partial or changed input."""
    if FRAME_RETRY_MARKER in source:
        if source.count(FRAME_RETRY_INSERT) != 1 or FRAME_RETRY_ANCHOR in source:
            raise SystemExit("gfx_anim frame retry patch is partial; refusing a blind repair")
        return source
    if source.count(FRAME_RETRY_ANCHOR) != 1:
        raise SystemExit("gfx_anim frame prepare anchor changed; refusing a blind patch")
    return source.replace(FRAME_RETRY_ANCHOR, FRAME_RETRY_INSERT, 1)


GFX_CORE_C = (
    ROOT
    / "managed_components"
    / "espressif2022__esp_emote_gfx"
    / "src"
    / "core"
    / "gfx_core.c"
)
GFX_CORE_H = (
    ROOT
    / "managed_components"
    / "espressif2022__esp_emote_gfx"
    / "include"
    / "core"
    / "gfx_core.h"
)
FPS_MARKER = "JarvisNano v5: runtime render cadence"
FPS_C_ANCHOR = """    if (xSemaphoreGiveRecursive(ctx->sync.render_mutex) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to release graphics lock");
        return ESP_ERR_INVALID_STATE;
    }

    return ESP_OK;
}
"""
FPS_C_INSERT = FPS_C_ANCHOR + f"""
/* {FPS_MARKER}. The loop renders every 1000/fps ms whether or not
 * anything changed, so the target fps IS the idle cost of the display; the
 * owner lowers it at rest. One u32 store the render task reads on its next
 * pass — no lock needed. */
esp_err_t gfx_emote_set_fps(gfx_handle_t handle, uint32_t fps)
{{
    gfx_core_context_t *ctx = (gfx_core_context_t *)handle;
    if (ctx == NULL || fps == 0) {{
        return ESP_ERR_INVALID_ARG;
    }}
    ctx->timer_mgr.fps = fps;
    return ESP_OK;
}}
"""
FPS_H_ANCHOR = "esp_err_t gfx_emote_unlock(gfx_handle_t handle);\n"
FPS_H_INSERT = FPS_H_ANCHOR + f"""
/* {FPS_MARKER}: change the target render rate after init. */
esp_err_t gfx_emote_set_fps(gfx_handle_t handle, uint32_t fps);
"""


GFX_SRC = ROOT / "managed_components" / "espressif2022__esp_emote_gfx" / "src" / "core"
PIPE_MARKER = "JarvisNano v5: pipelined strip flush"
PIPE_EDITS = (
    (
        GFX_SRC / "gfx_disp_priv.h",
        "    bool swap_act_buf;\n",
        f"""    bool swap_act_buf;
    /* {PIPE_MARKER}: completions counted by flush_ready,
     * submissions by the render task. The count, not the bit, frees a buffer. */
    uint32_t flush_done;
    uint32_t flush_sent;
""",
    ),
    (
        GFX_SRC / "gfx_disp.c",
        "    disp->swap_act_buf = swap_act_buf;\n",
        f"""    disp->swap_act_buf = swap_act_buf;
    /* {PIPE_MARKER}: count before the bit is set. */
    __atomic_add_fetch(&disp->flush_done, 1, __ATOMIC_RELEASE);
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """/**
 * @brief Render a single dirty area with dynamic height-based blocking
 */
""",
        f"""/* {PIPE_MARKER}. Block until `sent` strips have completed. The
 * completion count is the truth; WAIT_FLUSH_DONE is only the wake-up and is
 * cleared as the wait returns, so a stale or merged bit re-checks the count
 * instead of releasing a buffer still under DMA. Every flush_cb must end in
 * exactly one gfx_disp_flush_ready (the DMA ISR or the callback's own error
 * path), as before. */
static void gfx_render_wait_flush(gfx_disp_t *disp, uint32_t sent)
{{
    while ((int32_t)(__atomic_load_n(&disp->flush_done, __ATOMIC_ACQUIRE) - sent) < 0) {{
        xEventGroupWaitBits(disp->event_group, WAIT_FLUSH_DONE, pdTRUE, pdFALSE, portMAX_DELAY);
    }}
}}

/**
 * @brief Render a single dirty area with dynamic height-based blocking
 */
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """        if (flush_cb) {
            xEventGroupClearBits(disp->event_group, WAIT_FLUSH_DONE);

            uint32_t chunk_pixels""",
        """        if (flush_cb) {
            uint32_t chunk_pixels""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """            flush_cb(disp, x1, y1, x2, y2, buf_act);
            xEventGroupWaitBits(disp->event_group, WAIT_FLUSH_DONE, pdTRUE, pdFALSE, portMAX_DELAY);
""",
        f"""            flush_cb(disp, x1, y1, x2, y2, buf_act);
            /* {PIPE_MARKER}: wait for the PREVIOUS strip, whose
             * buffer is the one filled next, so this strip's DMA overlaps the
             * next strip's render. Single-buffered, wait for this one. */
            disp->flush_sent++;
            gfx_render_wait_flush(disp, disp->buf2 != NULL ? disp->flush_sent - 1 : disp->flush_sent);
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """        rendered_blocks += gfx_render_part_area(disp, area, i, rendered_blocks);
    }

    return rendered_blocks;
""",
        f"""        rendered_blocks += gfx_render_part_area(disp, area, i, rendered_blocks);
    }}

    /* {PIPE_MARKER}: the frame's last strip lands before the render
     * lock is released, so the next frame (and any object change) starts with
     * no DMA in flight. */
    gfx_render_wait_flush(disp, disp->flush_sent);

    return rendered_blocks;
""",
    ),
)


# Apply separately so a checkout with PIPE_EDITS already installed upgrades too.
WAKE_MARKER = "JarvisNano v5: recheck DMA completion after a missed wake"
WAKE_EDITS = (
    (
        GFX_SRC / "gfx_render.c",
        """        xEventGroupWaitBits(disp->event_group, WAIT_FLUSH_DONE, pdTRUE, pdFALSE, portMAX_DELAY);
""",
        f"""        /* {WAKE_MARKER}. The ISR
         * increments flush_done before posting the wake via the FreeRTOS
         * timer queue. A full queue can drop that wake. Poll again on
         * timeout, never release a buffer on elapsed time alone. */
        xEventGroupWaitBits(disp->event_group, WAIT_FLUSH_DONE, pdTRUE, pdFALSE,
                            pdMS_TO_TICKS(50) + 1U);
""",
    ),
)


STAGE_MARKER = "JarvisNano v5: optional full-frame staging"
STAGE_EDITS = (
    (
        GFX_CORE_H.with_name("gfx_disp.h"),
        "} gfx_disp_config_t;\n",
        f"""    /* {STAGE_MARKER}. A NULL pixels probe once per
     * dirty frame selects staging. Consume each full-width [y1,y2) strip
     * synchronously, then supply all output pixels in flush_cb. */
    bool (*stage_cb)(gfx_disp_t *disp, int y1, int y2, void *pixels);
}} gfx_disp_config_t;
""",
    ),
    (
        GFX_SRC / "gfx_disp_priv.h",
        "    gfx_disp_flush_cb_t flush_cb;\n",
        f"""    gfx_disp_flush_cb_t flush_cb;
    /* {STAGE_MARKER}. Render task only. */
    bool (*stage_cb)(gfx_disp_t *disp, int y1, int y2, void *pixels);
    enum {{ GFX_PASS_NORMAL, GFX_PASS_STAGE, GFX_PASS_PRESENT }} render_pass;
""",
    ),
    (
        GFX_SRC / "gfx_disp.c",
        "    new_disp->flush_cb = cfg->flush_cb;\n",
        f"""    new_disp->flush_cb = cfg->flush_cb;
    /* {STAGE_MARKER} */
    new_disp->stage_cb = cfg->stage_cb;
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """        gfx_sw_blend_fill(buf_act, \\
                          disp->flags.swap ? __builtin_bswap16(disp->bg_color.full) : disp->bg_color.full, \\
                          disp->buf_pixels);
        gfx_render_draw_child_objects(disp, x1, y1, x2, y2, buf_act);

        if (flush_cb) {
""",
        """        if (disp->render_pass != GFX_PASS_PRESENT) {
            gfx_sw_blend_fill(buf_act,
                              disp->flags.swap ? __builtin_bswap16(disp->bg_color.full) : disp->bg_color.full,
                              disp->buf_pixels);
            gfx_render_draw_child_objects(disp, x1, y1, x2, y2, buf_act);
        }

        if (disp->render_pass == GFX_PASS_STAGE) {
            (void)disp->stage_cb(disp, y1, y2, buf_act);
        } else if (flush_cb) {
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """    uint32_t rendered_blocks = 0;

    if (disp == NULL) {
        return 0;
    }
""",
        f"""    uint32_t rendered_blocks = 0;

    if (disp == NULL) {{
        return 0;
    }}

    /* {STAGE_MARKER}. The last frame drained its
     * DMA before returning. Reuse the current buffer as scratch without
     * swapping or signalling, then present via the normal DMA pipeline.
     * A transform can sample pixels outside any given dirty area. */
    if (disp->dirty_count && disp->stage_cb && disp->stage_cb(disp, 0, 0, NULL)) {{
        gfx_area_t full = {{ .x1 = 0, .y1 = 0,
                            .x2 = (int)disp->h_res - 1, .y2 = (int)disp->v_res - 1 }};
        disp->render_pass = GFX_PASS_STAGE;
        (void)gfx_render_part_area(disp, &full, 0, 0);
        disp->render_pass = GFX_PASS_PRESENT;
        rendered_blocks = gfx_render_part_area(disp, &full, 0, 0);
        disp->render_pass = GFX_PASS_NORMAL;
        gfx_render_wait_flush(disp, disp->flush_sent);
        return rendered_blocks;
    }}
""",
    ),
)


# Keep STAGE_EDITS intact: an already staged managed tree and a freshly
# resolved one reach exactly the same anchors here.
REUSE_MARKER = "JarvisNano v5: reuse staged source"
REUSE_FIELD = "    bool (*stage_cb)(gfx_disp_t *disp, int y1, int y2, void *pixels);\n"
REUSE_EDITS = (
    *(
        (
            path,
            REUSE_FIELD,
            REUSE_FIELD + f"""    /* {REUSE_MARKER}. Called once after a positive probe.
     * True skips all source strips. Finalize the transform here and
     * supply the complete output in flush_cb using the retained source. */
    bool (*reuse_cb)(void);
""",
        )
        for path in (GFX_CORE_H.with_name("gfx_disp.h"), GFX_SRC / "gfx_disp_priv.h")
    ),
    (
        GFX_SRC / "gfx_disp.c",
        "    new_disp->stage_cb = cfg->stage_cb;\n",
        f"""    new_disp->stage_cb = cfg->stage_cb;
    /* {REUSE_MARKER} */
    new_disp->reuse_cb = cfg->reuse_cb;
""",
    ),
    (
        GFX_SRC / "gfx_render.c",
        """        disp->render_pass = GFX_PASS_STAGE;
        (void)gfx_render_part_area(disp, &full, 0, 0);
""",
        f"""        /* {REUSE_MARKER}. Presentation still submits every strip. */
        if (!disp->reuse_cb || !disp->reuse_cb()) {{
            disp->render_pass = GFX_PASS_STAGE;
            (void)gfx_render_part_area(disp, &full, 0, 0);
        }}
""",
    ),
)


YIELD_MARKER = "JarvisNano v5: no tick floor on an overdue frame"
YIELD_EDITS = (
    (
        GFX_SRC / "gfx_core.c",
        """            uint32_t task_delay = gfx_cal_task_delay(timer_delay);

            xSemaphoreGiveRecursive(ctx->sync.render_mutex);
            vTaskDelay(pdMS_TO_TICKS(task_delay));
""",
        f"""            uint32_t task_delay = gfx_cal_task_delay(timer_delay);
            /* {YIELD_MARKER}. The floor sleeps to the next
             * tick, 0-10 ms at CONFIG_FREERTOS_HZ=100, even when the frame
             * just drawn overran its period and the next one is already due.
             * Then yield instead: drop to one above idle so every ready task
             * on this core runs first (the presenter at 3 takes the render
             * lock for faces and refreshes), then come back. A plain
             * taskYIELD would hand the lock straight back to this task.
             * IDLE still runs in the per-frame DMA waits. A frame not yet
             * due sleeps as before. */
            uint32_t fps_period = (ctx->timer_mgr.fps > 0) ? (1000 / ctx->timer_mgr.fps) : 30;
            bool frame_due = gfx_timer_tick_elaps(ctx->timer_mgr.last_tick) >= fps_period;

            xSemaphoreGiveRecursive(ctx->sync.render_mutex);
            if (frame_due) {{
                UBaseType_t prio = uxTaskPriorityGet(NULL);
                vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
                taskYIELD();
                vTaskPrioritySet(NULL, prio);
            }} else {{
                vTaskDelay(pdMS_TO_TICKS(task_delay));
            }}
""",
    ),
)


EAF_DECODER = GFX_SRC.parent / "lib" / "eaf" / "gfx_eaf_dec.c"
EAF_MARKER = "JarvisNano v5: retain the current face on parser failure"
EAF_ALLOC = "    entries = (eaf_frame_entry_t *)malloc(sizeof(eaf_frame_entry_t) * total_frames);\n"
EAF_INVALIDATE = """    if (anim->is_playing) {
        gfx_anim_stop(obj);
    }

    /* Invalidate the old animation */
    gfx_obj_invalidate(obj);

    if (anim->frame.header.width > 0) {
        eaf_free_header(&anim->frame.header);
        memset(&anim->frame.header, 0, sizeof(eaf_header_t));
    }
    anim->frame.frame_data = NULL;
    anim->frame.frame_size = 0;

"""
EAF_EDITS = (
    (
        EAF_DECODER,
        EAF_ALLOC,
        EAF_ALLOC + f"""    /* {EAF_MARKER}. */
    ESP_GOTO_ON_FALSE(entries != NULL, ESP_ERR_NO_MEM, err, TAG, "No mem for frame entries");
""",
    ),
    (
        GFX_ANIM,
        EAF_INVALIDATE + """    eaf_format_handle_t new_desc;
    eaf_init(src_data, src_len, &new_desc);
    if (new_desc == NULL) {
        ESP_LOGE(TAG, "Failed to initialize asset parser");
        return ESP_FAIL;
    }

""",
        f"""    /* {EAF_MARKER}. Decoder setup can return
     * before it writes the output handle. Validate before stopping playback. */
    eaf_format_handle_t new_desc = NULL;
    esp_err_t parser_err = eaf_init(src_data, src_len, &new_desc);
    if (parser_err != ESP_OK || new_desc == NULL) {{
        ESP_LOGE(TAG, "Failed to initialize asset parser");
        return parser_err != ESP_OK ? parser_err : ESP_FAIL;
    }}

""" + EAF_INVALIDATE,
    ),
)


CLEAR_MARKER = "JarvisNano v5: transparent decodes as black"
CLEAR_EDITS = (
    (
        EAF_DECODER,
        """                    gfx_color_t eaf_color;
                    eaf_palette_get_color(&frame_header, index, swap_bytes, &eaf_color);
""",
        f"""                    /* {CLEAR_MARKER}: the palette
                     * lookup leaves a fully transparent entry unwritten. */
                    gfx_color_t eaf_color = {{ .full = 0 }};
                    eaf_palette_get_color(&frame_header, index, swap_bytes, &eaf_color);
""",
    ),
)


CODEC = ROOT / "managed_components" / "espressif__esp_codec_dev"
CODEC_RMW_MARKER = "JarvisNano v5: a failed codec read never reaches a write"
CODEC_RMW_EDITS = (
    (
        CODEC / "device" / "es7210" / "es7210.c",
        """    int regv = 0;
    es7210_read_reg(codec, reg_addr, &regv);
""",
        f"""    int regv = 0;
    /* {CODEC_RMW_MARKER}. The read result used to be ignored:
     * a failed read left regv at 0 and the write below cleared every bit
     * outside update_bits, including the PGA-enable bit (0x10) that
     * es7210_mic_select set, which silenced the channel until a reopen. */
    int rd = ESP_CODEC_DEV_READ_FAIL;
    for (int attempt = 0; attempt < 3 && rd != ESP_CODEC_DEV_OK; attempt++) {{
        rd = es7210_read_reg(codec, reg_addr, &regv);
    }}
    if (rd != ESP_CODEC_DEV_OK) {{
        return rd;
    }}
""",
    ),
    (
        CODEC / "device" / "es8311" / "es8311.c",
        """    int ret = es8311_read_reg(codec, ES8311_DAC_REG31, &regv);
    regv &= 0x9f;
""",
        f"""    /* {CODEC_RMW_MARKER}. Unmuting on a failed read would
     * write a zeroed register; a failed read while muting still writes the
     * mute bits, because silence is the safe direction. */
    int ret = ESP_CODEC_DEV_READ_FAIL;
    for (int attempt = 0; attempt < 3 && ret != ESP_CODEC_DEV_OK; attempt++) {{
        ret = es8311_read_reg(codec, ES8311_DAC_REG31, &regv);
    }}
    if (ret != ESP_CODEC_DEV_OK && !mute) {{
        return ret;
    }}
    regv &= 0x9f;
""",
    ),
    (
        CODEC / "platform" / "audio_codec_ctrl_i2c.c",
        """#define DEFAULT_I2C_TRANS_TIMEOUT (100)
""",
        f"""/* {CODEC_RMW_MARKER}. The IDF master driver waits for its
 * bus lock (a plain binary semaphore, no priority inheritance) with this same
 * timeout, so a low-priority task preempted while holding the shared bus can
 * time out a codec call that would have succeeded a moment later. */
#define DEFAULT_I2C_TRANS_TIMEOUT (250)
""",
    ),
    (
        CODEC / "platform" / "audio_codec_ctrl_i2c.c",
        """data_len, DEFAULT_I2C_TRANS_TIMEOUT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Fail to read from dev %x", i2c_ctrl->addr);
""",
        """data_len, DEFAULT_I2C_TRANS_TIMEOUT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Fail to read from dev %x: %s", i2c_ctrl->addr, esp_err_to_name(ret));
""",
    ),
    (
        CODEC / "platform" / "audio_codec_ctrl_i2c.c",
        """        ESP_LOGE(TAG, "Fail to write to dev %x", i2c_ctrl->addr);
    }
    return ret ? ESP_CODEC_DEV_WRITE_FAIL : ESP_CODEC_DEV_OK;
}
#endif""",
        """        ESP_LOGE(TAG, "Fail to write to dev %x: %s", i2c_ctrl->addr, esp_err_to_name(ret));
    }
    return ret ? ESP_CODEC_DEV_WRITE_FAIL : ESP_CODEC_DEV_OK;
}
#endif""",
    ),
)


def patch_group(marker: str, edits, label: str, check: bool,
                changed: list[str], missing: list[str]) -> None:
    """All-or-nothing anchored edits across several files under one marker."""
    paths = sorted({path for path, _, _ in edits})
    if not all(path.is_file() for path in paths):
        if check:
            missing.append(f"{label} (source missing)")
        return
    texts = {path: path.read_text() for path in paths}
    present = [marker in texts[path] for path in paths]
    if all(present):
        return
    if any(present):
        raise SystemExit(f"{label} patch is partial; refusing a blind repair")
    if check:
        missing.append(label)
        return
    for path, anchor, insert in edits:
        if texts[path].count(anchor) != 1:
            raise SystemExit(f"{label} anchor changed in {path.name}; refusing a blind patch")
        texts[path] = texts[path].replace(anchor, insert, 1)
    for path in paths:
        path.write_text(texts[path])
    changed.append(label)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check",
        action="store_true",
        help="verify the managed source already contains every required patch",
    )
    args = parser.parse_args()

    if not WS_CLIENT.is_file():
        raise SystemExit(
            "managed esp_websocket_client is missing; run IDF dependency "
            "resolution before patch-v5-managed.py"
        )

    source = WS_CLIENT.read_text()
    changed: list[str] = []
    missing: list[str] = []

    if BACKPRESSURE_MARKER not in source:
        if args.check:
            missing.append("would-block fix")
        else:
            if source.count(BACKPRESSURE_ANCHOR) != 1:
                raise SystemExit(
                    "esp_websocket_client send-error anchor changed; refusing a blind patch"
                )
            source = source.replace(
                BACKPRESSURE_ANCHOR,
                BACKPRESSURE_INSERT + BACKPRESSURE_ANCHOR,
                1,
            )
            changed.append("would-block fix")

    task_fragments = (
        TASK_MARKER,
        '#include "freertos/idf_additions.h"',
        "vTaskDeleteWithCaps(NULL);",
    )
    task_present = [fragment in source for fragment in task_fragments]
    if any(task_present) and not all(task_present):
        raise SystemExit(
            "esp_websocket_client PSRAM-task patch is partial; refusing a blind repair"
        )
    if not all(task_present):
        if args.check:
            missing.append("PSRAM websocket task stack")
        else:
            anchors = (
                (TASK_INCLUDE_ANCHOR, TASK_INCLUDE_INSERT),
                (TASK_DELETE_ANCHOR, TASK_DELETE_INSERT),
                (TASK_CREATE_ANCHOR, TASK_CREATE_INSERT),
            )
            for anchor, insert in anchors:
                if source.count(anchor) != 1:
                    raise SystemExit(
                        "esp_websocket_client task anchor changed; refusing a blind patch"
                    )
                source = source.replace(anchor, insert, 1)
            changed.append("PSRAM websocket task stack")

    ws_changed = bool(changed)

    if GFX_ANIM.is_file():
        gfx_source = GFX_ANIM.read_text()
        if PALETTE_MARKER not in gfx_source:
            if args.check:
                missing.append("gfx palette PSRAM fallback")
            else:
                if gfx_source.count(PALETTE_ANCHOR) != 1:
                    raise SystemExit(
                        "gfx_anim palette anchor changed; refusing a blind patch"
                    )
                gfx_source = gfx_source.replace(PALETTE_ANCHOR, PALETTE_INSERT, 1)
                changed.append("gfx palette PSRAM fallback")
        if FRAME_RETRY_MARKER in gfx_source:
            apply_frame_retry(gfx_source)  # validate the complete idempotent patch
        else:
            if args.check:
                missing.append("gfx animation frame prepare retry")
            else:
                gfx_source = apply_frame_retry(gfx_source)
                changed.append("gfx animation frame prepare retry")
        if not args.check:
            GFX_ANIM.write_text(gfx_source)
    elif args.check:
        missing.append("gfx palette/frame retry fixes (gfx_anim.c missing)")

    if GFX_CORE_C.is_file() and GFX_CORE_H.is_file():
        core_c = GFX_CORE_C.read_text()
        core_h = GFX_CORE_H.read_text()
        present = (FPS_MARKER in core_c, FPS_MARKER in core_h)
        if any(present) and not all(present):
            raise SystemExit(
                "gfx_core render-cadence patch is partial; refusing a blind repair"
            )
        if not all(present):
            if args.check:
                missing.append("gfx runtime render cadence")
            else:
                if core_c.count(FPS_C_ANCHOR) != 1 or core_h.count(FPS_H_ANCHOR) != 1:
                    raise SystemExit(
                        "gfx_core cadence anchor changed; refusing a blind patch"
                    )
                GFX_CORE_C.write_text(core_c.replace(FPS_C_ANCHOR, FPS_C_INSERT, 1))
                GFX_CORE_H.write_text(core_h.replace(FPS_H_ANCHOR, FPS_H_INSERT, 1))
                changed.append("gfx runtime render cadence")
    elif args.check:
        missing.append("gfx runtime render cadence (gfx_core.c missing)")

    if ws_changed:
        WS_CLIENT.write_text(source)

    patch_group(SETUP_MARKER, SETUP_EDITS, "websocket setup fragments",
                args.check, changed, missing)
    patch_group(PIPE_MARKER, PIPE_EDITS, "gfx pipelined strip flush",
                args.check, changed, missing)
    patch_group(WAKE_MARKER, WAKE_EDITS, "gfx DMA wake recovery",
                args.check, changed, missing)
    patch_group(STAGE_MARKER, STAGE_EDITS, "gfx optional full-frame staging",
                args.check, changed, missing)
    patch_group(REUSE_MARKER, REUSE_EDITS, "gfx reuse staged source",
                args.check, changed, missing)
    patch_group(YIELD_MARKER, YIELD_EDITS, "gfx no tick floor on an overdue frame",
                args.check, changed, missing)
    patch_group(CLEAR_MARKER, CLEAR_EDITS, "eaf transparent decodes as black",
                args.check, changed, missing)
    patch_group(EAF_MARKER, EAF_EDITS, "eaf parser allocation recovery",
                args.check, changed, missing)
    patch_group(CODEC_RMW_MARKER, CODEC_RMW_EDITS, "codec failed read never writes",
                args.check, changed, missing)

    if missing:
        raise SystemExit("v5 managed patch missing: " + ", ".join(missing))
    if changed:
        print("v5 managed patch: applied " + ", ".join(changed))
    else:
        print("v5 managed patch: all fixes present")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
