/*
 * Copyright 2026 Jens A. Koch.
 * SPDX-License-Identifier: MIT
 * This file is part of jakoch/pinghq.
 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    /* Decodes a waitpid() status into a shell-style exit code
     * (128 + signal number when the child was killed by a signal).
     * Returns -1 for an unknown status. */
    int pinghq_wait_exit_code(int status);

#ifdef __cplusplus
} /* extern "C" */
#endif
