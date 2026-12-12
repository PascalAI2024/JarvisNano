/* SPDX-License-Identifier: Apache-2.0
 * One wire vocabulary for the renderer, synthesizer and host tools.
 * The index is internal. Clients send the name, never the ordinal.
 */
#ifndef JR_PORTS_EXPRESSION_H
#define JR_PORTS_EXPRESSION_H

#include <string.h>

typedef enum {
    EX_HELLO, EX_CURIOUS, EX_THINKING, EX_HAPPY,
    EX_PROUD, EX_OOPS, EX_SLEEPY, EX_LOVE,
    EX_LISTENING, EX_SCANNING, EX_WINK, EX_LAUGHING,
    EX_ALERT, EX_WORKING, EX_SUCCESS, EX_PARTY
} ex_mood_t;
typedef enum { EX_CYBER, EX_VINTAGE, EX_CLAY, EX_NOVA, EX_RUBY, EX_VEGA, EX_IRIS } ex_style_t;

#define JR_EX_MOODS (EX_PARTY + 1)
#define JR_EX_STYLES (EX_IRIS + 1)
#define JR_EX_COUNT (JR_EX_MOODS * JR_EX_STYLES)

static inline const char *jr_expression_mood(ex_mood_t mood)
{
    static const char *const names[JR_EX_MOODS] = {
        [EX_HELLO] = "hello",
        [EX_CURIOUS] = "curious",
        [EX_THINKING] = "thinking",
        [EX_HAPPY] = "happy",
        [EX_PROUD] = "proud",
        [EX_OOPS] = "oops",
        [EX_SLEEPY] = "sleepy",
        [EX_LOVE] = "love",
        [EX_LISTENING] = "listening",
        [EX_SCANNING] = "scanning",
        [EX_WINK] = "wink",
        [EX_LAUGHING] = "laughing",
        [EX_ALERT] = "alert",
        [EX_WORKING] = "working",
        [EX_SUCCESS] = "success",
        [EX_PARTY] = "party",
    };
    return (unsigned)mood < JR_EX_MOODS ? names[mood] : NULL;
}

static inline const char *jr_expression_prefix(ex_style_t style)
{
    static const char *const prefixes[JR_EX_STYLES] = {"", "vintage.", "clay.", "nova.", "ruby.", "vega.", "iris."};
    return (unsigned)style < JR_EX_STYLES ? prefixes[style] : NULL;
}

static inline int jr_expression_index(const char *name)
{
    if (!name) return -1;
    int style = EX_CYBER;
    for (int i = 1; i < JR_EX_STYLES; ++i) {
        const char *prefix = jr_expression_prefix((ex_style_t)i);
        size_t len = strlen(prefix);
        if (!strncmp(name, prefix, len)) {
            name += len;
            style = i;
            break;
        }
    }
    for (int i = 0; i < JR_EX_MOODS; ++i) {
        if (!strcmp(name, jr_expression_mood((ex_mood_t)i))) return style * JR_EX_MOODS + i;
    }
    return -1;
}

#endif
