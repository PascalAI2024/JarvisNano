// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char text[800];
    size_t used;
    bool ready, done, failed;
} jr_consult_state_t;

typedef enum {
    JR_CONSULT_WAIT, JR_CONSULT_SEND, JR_CONSULT_DONE, JR_CONSULT_ERROR
} jr_consult_step_t;

bool jr_consult_question(const char *args_json, char *out, size_t cap);
const char *jr_consult_setup(void);
char *jr_consult_prompt(const char *question);
jr_consult_step_t jr_consult_receive(jr_consult_state_t *s, const char *json, size_t len);
bool jr_consult_result(const jr_consult_state_t *s, char *out, size_t cap);
