/* SPDX-License-Identifier: Apache-2.0 */
#ifndef JR_DISPLAY_TEST_JOB_CARD_CASES_H
#define JR_DISPLAY_TEST_JOB_CARD_CASES_H

static const char job_shortest[] = "A";
static const char job_longest[] =
    "Audit the café menu for \"crème brûlée\" and \\lookup ${prix}; "
    "list prices, tag each allergen and send back a brief report.";

static void job_widest(char goal[JR_DISPLAY_JOB_GOAL_CAP])
{
    /* The widest advance in the approval atlas is 18 px, shared by these
     * three glyphs. No word break can help this fixture. */
    for (unsigned i = 0; i < JR_DISPLAY_JOB_GOAL_MAX; ++i) {
        memcpy(goal + 2 * i, i % 3 == 0 ? "Æ" : i % 3 == 1 ? "¾" : "©", 2);
    }
    goal[2 * JR_DISPLAY_JOB_GOAL_MAX] = '\0';
}

static const jr_display_surface_t job_queued = {
    .kind = JR_DISPLAY_SURFACE_RESULT,
    .title = "JOB QUEUED", .body = "I will let you know when it is ready.",
};
static const jr_display_surface_t job_failed = {
    .kind = JR_DISPLAY_SURFACE_RESULT,
    .title = "JOB FAILED", .body = "Could not send the job.",
};

#endif
