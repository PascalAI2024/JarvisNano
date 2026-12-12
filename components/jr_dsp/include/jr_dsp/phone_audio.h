/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdint.h>
#include <string.h>

/* Independent 16 ms IMA ADPCM blocks. Start with the first PCM sample
 * and the carried step index. 255 low-nibble-first deltas follow.
 * Little-endian fields keep the wire identical on every host. */
#define JR_PHONE_SAMPLES 256
#define JR_PHONE_PACKET 134
#define JR_PHONE_MAX_FRAMES 500

static inline uint8_t jr_phone_encode(const int16_t *pcm, uint16_t seq,
                                      uint8_t step_index, uint8_t *packet)
{
    static const int step[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,
        50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,
        253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,
        1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
        3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,
        10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,
        27086,29794,32767
    };
    static const int8_t adjust[8] = {-1,-1,-1,-1,2,4,6,8};
    int index = step_index > 88 ? 88 : step_index;
    int predicted = pcm[0];
    packet[0] = 'A';
    packet[1] = (uint8_t)seq;
    packet[2] = (uint8_t)(seq >> 8);
    packet[3] = (uint8_t)predicted;
    packet[4] = (uint8_t)((uint16_t)predicted >> 8);
    packet[5] = (uint8_t)index;
    for (int i = 0; i < JR_PHONE_SAMPLES - 1; ++i) {
        int diff = pcm[i + 1] - predicted;
        unsigned code = diff < 0 ? 8U : 0U;
        if (diff < 0) diff = -diff;
        int weight = step[index], delta = weight >> 3;
        for (unsigned bit = 4; bit > 0; bit >>= 1, weight >>= 1) {
            if (diff >= weight) {
                diff -= weight;
                delta += weight;
                code |= bit;
            }
        }
        predicted += (code & 8) ? -delta : delta;
        if (predicted > INT16_MAX) predicted = INT16_MAX;
        if (predicted < INT16_MIN) predicted = INT16_MIN;
        index += adjust[code & 7];
        if (index < 0) index = 0;
        if (index > 88) index = 88;
        if (i & 1) packet[6 + i / 2] |= code << 4;
        else packet[6 + i / 2] = code;
    }
    return (uint8_t)index;
}
