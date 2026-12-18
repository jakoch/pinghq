// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "CommonPasswords.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace
{

    // Ranked common passwords that can pass the 15-character policy, from the
    // SecLists xato-net top-100k list (MIT) plus curated long forms. Sorted for
    // binary search; all entries are lower-case.
    constexpr std::array<std::string_view, 94> kCommonPasswords = {
        "000000000000000",     "111111111111111",      "11111111111111111111",
        "111222333444555",     "1213141516171819",     "122333444455555",
        "123123123123123",     "123451234512345",      "12345678",
        "1234567812345678",    "1234567887654321",     "12345678900987654321",
        "123456789012345",     "1234567890123456",     "12345678901234567890",
        "1234567890987654321", "1234567890qwerty",     "1234567890qwertyuiop",
        "123456789101112",     "123456789123456",      "123456789123456789",
        "12345678987654321",   "1234567899876543",     "123456789987654321",
        "123456789qwerty",     "12345678qwertyu",      "1234qwerasdfzxcv",
        "1324354657687980",    "1q2w3e4r5t6y7u8i",     "1qa2ws3ed4rf5tg",
        "1qaz2wsx3edc4rfv",    "1qazxsw23edcvfr4",     "2222333344445555",
        "23176djivanfros",     "277rte87hryloitru",    "30secondstomars",
        "420842084208555",     "abc123456789012",      "abcdef123456789",
        "aksjdlasdakj89879",   "bhrh0h2oof6xbqjeh",    "bpgjldsgjldthnf",
        "cfvfzcxfcnkbdfz",     "cheaphornybastard",    "efwe5tgwa5twhgd",
        "hd764nw5d7e1vb1",     "hd764nw5d7e1vbv",      "hjpjxrf23062007",
        "iloveyou1234567",     "iloveyou12345678",     "letmein",
        "letmein12345678",     "lhbjkjubz2957704",     "lytdybrbdfvgbhf",
        "mailcreated5240",     "manchesterunited",     "momsanaladventure",
        "ne_e_pod_chehyl",     "nemvxyheqdd5oqxyxyzi", "neversaymypassword",
        "nick1234-rem936",     "passw0rd1234567",      "password",
        "password1234567",     "password12345678",     "password123456789",
        "password1234567890",  "passwordassword",      "passwordpassword",
        "passwordstandard",    "perasperaadastra",     "perfectexploiter",
        "polniypizdec0211",    "polniypizdec1102",     "polniypizdec110211",
        "princess1234567",     "q1w2e3r4t5y6u7i8",     "q1w2e3r4t5y6u7i8o9p0",
        "qazwsxedcrfvtgb",     "qwertasdfgzxcvb",      "qwerty",
        "qwerty123456789",     "qwertyuiop12345",      "qwertyuiop123456",
        "qwertyuiop123456789", "qwertyuiopasdfg",      "qwertyuiopasdfgh",
        "qwertyuiopasdfghjkl", "sunshine1234567",      "welcome12345678",
        "welcome123456789",    "zaq12wsx1234567",      "zqjphsyf6ctifgu",
        "zxcvbnm123456789",
    };

} // namespace

bool is_common_password(std::string_view password)
{
    std::string lowered(password);
    std::ranges::transform(lowered, lowered.begin(), [](char const raw) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(raw)));
    });
    return std::ranges::binary_search(kCommonPasswords, lowered);
}
