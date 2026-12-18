/*
 * Copyright 2025-2026 Jens A. Koch.
 * SPDX-License-Identifier: MIT
 * This file is part of jakoch/pinghq.
 */

#pragma once

#include <stddef.h>
#include <stdio.h>

#include <mongoose.h>

#ifdef __cplusplus
extern "C"
{
#endif

    int pinghq_open(char const * path, int flags, int mode);
    int pinghq_fclose(FILE* stream);
    void pinghq_http_reply_raw(
        struct mg_connection* c, int status, char const * headers, char const * body, size_t len);

#ifdef __cplusplus
} /* extern "C" */
#endif
