/*
 * Copyright 2025-2026 Jens A. Koch.
 * SPDX-License-Identifier: MIT
 * This file is part of jakoch/pinghq.
 *
 * Boundary shims for C-style varargs APIs.
 *
 * clang-tidy `cppcoreguidelines-pro-type-vararg` forbids calling C-style
 * vararg functions from C++; isolate such calls here. The C++ side uses the
 * non-varargs wrappers declared in VarargsShims.h.
 */
#include "VarargsShims.h"

#include <stdio.h>

#ifndef _WIN32
    #include <fcntl.h>
#endif

#include <mongoose.h>

int pinghq_open(char const * path, int flags, int mode)
{
#ifndef _WIN32
    return open(path, flags, mode);
#else
    (void)path;
    (void)flags;
    (void)mode;
    return -1;
#endif
}

int pinghq_fclose(FILE* stream)
{
    return fclose(stream);
}

void pinghq_http_reply_raw(struct mg_connection* c, int status, char const * headers, char const * body, size_t len)
{
    mg_http_reply(c, status, headers, "%.*s", (int)len, len == 0 ? "" : body);
}
