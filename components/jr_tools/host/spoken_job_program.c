/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>

#include "jr_tools/jr_tools.h"

int main(int argc, char **argv)
{
    char program[4096];
    if (argc != 5 || jr_tools_build_spoken_job_code(argv[1], argv[2], argv[3], argv[4],
                                                       program, sizeof program) !=
                         JR_TOOL_TEMPLATE_OK) {
        return 1;
    }
    return fputs(program, stdout) == EOF;
}
