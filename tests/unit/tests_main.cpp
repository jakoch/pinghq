// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include <catch2/catch_test_macros.hpp>

#include <mongoose.h>

namespace
{

    // Mongoose logs every connection at debug level by default. The tests
    // assert behavior, not wire logs, so silence them once for the process.
    // The initializer is dynamic on purpose; -Wglobal-constructors is the only
    // warning it triggers.
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wglobal-constructors"
#endif
    int const mongoose_log_silenced = (mg_log_set(MG_LL_NONE), 0);
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

} // namespace

TEST_CASE("harness runs")
{
    CHECK(true);
}
