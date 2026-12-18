/*
 * Copyright 2026 Jens A. Koch.
 * SPDX-License-Identifier: MIT
 * This file is part of jakoch/pinghq.
 *
 * Boundary shim for waitpid() status macros.
 *
 * WIFEXITED/WEXITSTATUS/WIFSIGNALED/WTERMSIG are C macros from
 * <sys/wait.h>. Decoding them here keeps the C++ side free of the
 * macros, which clang's include-cleaner cannot attribute to a header
 * when <string> has already pulled in a transitive declaration.
 */
#include "WaitShims.h"

#ifndef _WIN32
    #include <sys/wait.h>
#endif

int pinghq_wait_exit_code(int status)
{
#ifndef _WIN32
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
#else
    (void)status;
#endif
    return -1;
}
