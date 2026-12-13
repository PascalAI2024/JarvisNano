/* SPDX-License-Identifier: Apache-2.0
 * A whole-screen turn, drawn directly into the same DMA strips as Home.
 * The renderer owns all state below. Only the first strip samples voice.
 */
static ex_pose_t talk_pose(uint32_t frame, uint32_t ms, uint32_t age)
{
    return ex_character_pose(talk_expression(frame), ms, age, false);
}

static void talk_rows(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels)
{
    static wave_voice_t voice;
    static ex_pose_t pose;
    static uint32_t previous, start;
    static jr_wave_mode_t ring;
    static const char *phase, *hint;
    static uint8_t hold;
    if (y1 == 0) {
        const uint32_t frame = atomic_load(&s_talk_frame);
        const jr_talk_mode_t mode = (jr_talk_mode_t)(frame & 255);
        const uint32_t ms = s_fade_prev_ms;
        /* A tool reaction carries on through a change of speaker. */
        if ((frame >> 8) != (previous >> 8) || (!(frame >> 8) && frame != previous))
            start = ms;
        previous = frame;
        const uint32_t cmd = __atomic_load_n(&ctx->requested_word, __ATOMIC_ACQUIRE);
        const jr_face_t lane = (jr_face_t)((cmd & JR_DISPLAY_CMD_FACE_MASK) >> JR_DISPLAY_CMD_FACE_SHIFT);
        const bool speaking = mode == JR_TALK_SPEAKING;
        const bool listening = mode == JR_TALK_LISTENING;
        const bool live = (speaking && lane == JR_FACE_SPEAKING) ||
                          (listening && lane == JR_FACE_LISTENING);
        uint8_t bands[16];
        spectrum_load(bands);
        wave_voice_tick(&voice, ms, live ? lane : JR_FACE_IDLE, cmd & JR_DISPLAY_CMD_AMP_MASK, bands);
        pose = talk_pose(frame, ms, ms - start);
        pose.speaking = speaking;
        pose.listening = listening;
        pose.amp = voice.amp;
        memcpy(pose.bands, voice.bands, sizeof pose.bands);
        ring = speaking ? JR_WAVE_SPEAK : listening ? JR_WAVE_LISTEN :
               mode == JR_TALK_THINKING ? JR_WAVE_THINK : JR_WAVE_IDLE;
        phase = speaking ? "SPEAKING" : listening ? "LISTENING" :
                mode == JR_TALK_THINKING ? "THINKING" : "READY";
        hint = speaking ? "TAP TO CUT IN" : mode == JR_TALK_READY ? "YOUR TURN" : "HOLD TO MUTE";
        hold = __atomic_load_n(&s_commit_pct, __ATOMIC_ACQUIRE);
        s_frame_motion = MOTION_EXPRESSION;
    }
    const bool swap = ctx->board.swap_color_bytes;
    home_ring_rows(pixels, y1, y2, swap, s_fade_prev_ms, ring, pose.amp, 255, s_tilt.x, s_tilt.y);
    draw_expression(ctx, y1, y2, pixels, &pose, phase);
    /* Portraits keep their own lips. Put the live trace in the narrow
     * space between the chin and the phase, clear of the captions. */
    if (pose.style != EX_CYBER && (pose.listening || pose.speaking) && y1 < 339 && y2 > 303) {
        ex_row_t r = {.px = pixels, .lo = 0, .hi = HUD_W - 1, .swap = swap};
        for (r.y = y1; r.y < y2; ++r.y, r.px += HUD_W) {
            sp_pill_row(r.px, r.y, 0, HUD_W-1, SP_CX, 321, 80, 17,
                        0x0823, 255, 0x426c, 255, swap);
            if (pose.listening) ex_listen_bars(&r, &pose, true);
            else ex_hud_voice(&r, &pose);
        }
    }
    if (hold) hud_overlay_commit(pixels, y1, y2 - y1, swap, hold, 255);
    if (y2 <= 374 || y1 > 428) return;
    /* Allow only real reply text in this band. App names, ambient hints,
     * leases and old messages must never appear across the character. */
    const bool words = pose.speaking && s_capd_transcript && s_cap_alpha > 0;
    const int lines = words && s_capd_line[1][0] ? 2 : 1;
    for (int i = 0; i < lines; ++i) {
        const char *text = words ? s_capd_line[i] : hint;
        sg_txt_t label;
        sg_txt_make(&label, GLASS_FONT_LABEL, text, (int)strlen(text), SP_CX,
                    lines == 1 ? 391 : 379 + 23 * i, words ? 0 : 1,
                    words ? SP_C_INK : 0xa556, words ? (s_cap_alpha * 255) >> 8 : 255);
        for (int y = y1; y < y2; ++y) {
            int lo = 0, hi = HUD_W - 1;
            if (sp_clip(y, &lo, &hi))
                sg_txt_row(pixels + (size_t)(y - y1) * HUD_W, y, lo, hi, swap, &label);
        }
    }
}
