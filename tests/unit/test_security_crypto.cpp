// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/random.h"
#include "webhmi/security/sha256.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace webhmi {
namespace security {
namespace {

std::string hex(const std::uint8_t* data, std::size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 15U]);
    }
    return out;
}

std::string hex(const Sha256Digest& d) {
    return hex(d.data(), d.size());
}

std::string unhex(const std::string& text) {
    std::string out;
    if (text == "-") {
        return out;
    }
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        out.push_back(static_cast<char>(std::stoi(text.substr(i, 2), nullptr, 16)));
    }
    return out;
}

// ---- FIPS 180-4 and RFC 4231, the published values

TEST(Sha256, PublishedVectors) {
    EXPECT_EQ(hex(sha256("")),
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(hex(sha256("abc")),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(hex(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(Sha256, AMillionAs) {
    Sha256 h;
    const std::string chunk(1000, 'a');
    for (int i = 0; i < 1000; ++i) {
        h.update(chunk);
    }
    EXPECT_EQ(hex(h.finish()), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256, TheSplitOfTheInputIsNotSeenInTheResult) {
    std::string data;
    for (int i = 0; i < 300; ++i) {
        data.push_back(static_cast<char>(i * 7 + 1));
    }
    const std::string whole = hex(sha256(data));
    for (std::size_t cut = 0; cut <= data.size(); cut += 13) {
        Sha256 h;
        h.update(data.data(), cut);
        h.update(data.data() + cut, data.size() - cut);
        EXPECT_EQ(hex(h.finish()), whole) << "cut at " << cut;
    }
}

TEST(Sha256, CanBeUsedAgainAfterReset) {
    Sha256 h;
    h.update("abc");
    (void)h.finish();
    h.reset();
    h.update("abc");
    EXPECT_EQ(hex(h.finish()), hex(sha256("abc")));
}

TEST(HmacSha256, Rfc4231) {
    // test case 1
    EXPECT_EQ(hex(hmac_sha256(std::string(20, '\x0b'), "Hi There")),
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    // test case 2
    EXPECT_EQ(hex(hmac_sha256("Jefe", "what do ya want for nothing?")),
              "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    // test case 6: a key longer than the block is hashed first
    EXPECT_EQ(hex(hmac_sha256(std::string(131, '\xaa'),
                              "Test Using Larger Than Block-Size Key - Hash Key First")),
              "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

TEST(Pbkdf2, Rfc7914Section11) {
    std::array<std::uint8_t, 64> out{};
    ASSERT_TRUE(pbkdf2_hmac_sha256("passwd", "salt", 1, out.data(), out.size()));
    EXPECT_EQ(hex(out.data(), out.size()),
              "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
              "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    ASSERT_TRUE(pbkdf2_hmac_sha256("Password", "NaCl", 80000, out.data(), out.size()));
    EXPECT_EQ(hex(out.data(), out.size()),
              "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56"
              "a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d");
}

TEST(Pbkdf2, RefusesWhatItCannotDo) {
    std::array<std::uint8_t, 8> out{};
    out.fill(0x55);
    EXPECT_FALSE(pbkdf2_hmac_sha256("p", "s", 0, out.data(), out.size()));
    EXPECT_FALSE(pbkdf2_hmac_sha256("p", "s", 1, out.data(), 0));
    EXPECT_FALSE(pbkdf2_hmac_sha256("p", "s", 1, nullptr, 8));
    for (const std::uint8_t b : out) {
        EXPECT_EQ(b, 0x55) << "nothing was written";
    }
}

// ---- an independent implementation (Python's hashlib and hmac): tests/golden/crypto-vectors.txt,
// written by scripts/gen-crypto-vectors.py

TEST(CryptoVectors, TheFileOfTheIndependentImplementation) {
    std::ifstream in(std::string(WEBHMI_SOURCE_DIR) + "/tests/golden/crypto-vectors.txt");
    ASSERT_TRUE(in.good());
    std::string line;
    int sha = 0;
    int mac = 0;
    int kdf = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::istringstream fields(line);
        std::string kind;
        fields >> kind;
        if (kind == "sha256") {
            std::string data;
            std::string expected;
            fields >> data >> expected;
            EXPECT_EQ(hex(sha256(unhex(data))), expected) << line;
            ++sha;
        } else if (kind == "hmac") {
            std::string key;
            std::string data;
            std::string expected;
            fields >> key >> data >> expected;
            EXPECT_EQ(hex(hmac_sha256(unhex(key), unhex(data))), expected) << line;
            ++mac;
        } else if (kind == "pbkdf2") {
            std::string pw;
            std::string salt;
            std::uint32_t iterations = 0;
            std::size_t length       = 0;
            std::string expected;
            fields >> pw >> salt >> iterations >> length >> expected;
            std::vector<std::uint8_t> out(length);
            ASSERT_TRUE(pbkdf2_hmac_sha256(unhex(pw), unhex(salt), iterations, out.data(), length));
            EXPECT_EQ(hex(out.data(), out.size()), expected) << line;
            ++kdf;
        } else {
            ADD_FAILURE() << "unknown line: " << line;
        }
    }
    EXPECT_GE(sha, 18);
    EXPECT_GE(mac, 40);
    EXPECT_GE(kdf, 12);
}

// ---- the rest

TEST(ConstantTimeEqual, AnswersLikeMemcmpForEqualityAndSeesEveryByte) {
    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    EXPECT_TRUE(constant_time_equal(a.data(), b.data(), a.size()));
    EXPECT_TRUE(constant_time_equal(a.data(), b.data(), 0));
    for (std::size_t i = 0; i < a.size(); ++i) {
        b = a;
        b[i] ^= 0x01;
        EXPECT_FALSE(constant_time_equal(a.data(), b.data(), a.size())) << "byte " << i;
    }
}

TEST(SecureZero, ClearsTheMemory) {
    std::array<std::uint8_t, 16> a{};
    a.fill(0xAB);
    secure_zero(a.data(), a.size());
    for (const std::uint8_t b : a) {
        EXPECT_EQ(b, 0);
    }
}

TEST(RandomBytes, FillsAndDoesNotRepeat) {
    std::set<std::string> seen;
    for (int i = 0; i < 64; ++i) {
        std::array<std::uint8_t, 32> a{};
        ASSERT_TRUE(random_bytes(a.data(), a.size()));
        seen.insert(hex(a.data(), a.size()));
    }
    EXPECT_EQ(seen.size(), 64U) << "32 random bytes do not repeat in 64 tries";
    EXPECT_TRUE(random_bytes(nullptr, 0));
    std::vector<std::uint8_t> big(1 << 20);
    ASSERT_TRUE(random_bytes(big.data(), big.size()));
    EXPECT_GT(std::set<std::uint8_t>(big.begin(), big.end()).size(), 250U) << "all the byte values";
}

TEST(Base64, KnownTextsAndTheTwoAlphabets) {
    const auto text = [](std::string_view s, bool url) {
        return base64_encode(reinterpret_cast<const std::uint8_t*>(s.data()), s.size(), url);
    };
    EXPECT_EQ(text("", false), "");
    EXPECT_EQ(text("f", false), "Zg");
    EXPECT_EQ(text("fo", false), "Zm8");
    EXPECT_EQ(text("foo", false), "Zm9v");
    EXPECT_EQ(text("foob", false), "Zm9vYg");
    const std::array<std::uint8_t, 3> odd = {0xfb, 0xff, 0xbf};
    EXPECT_EQ(base64_encode(odd.data(), odd.size(), false), "+/+/");
    EXPECT_EQ(base64_encode(odd.data(), odd.size(), true), "-_-_");
}

TEST(Base64, RoundTripsEveryLength) {
    for (const bool url : {false, true}) {
        for (std::size_t n = 0; n < 70; ++n) {
            std::vector<std::uint8_t> data(n);
            for (std::size_t i = 0; i < n; ++i) {
                data[i] = static_cast<std::uint8_t>(i * 37 + n);
            }
            const std::string text = base64_encode(data.data(), data.size(), url);
            std::vector<std::uint8_t> back;
            ASSERT_TRUE(base64_decode(text, url, &back)) << text;
            EXPECT_EQ(back, data);
        }
    }
}

TEST(Base64, ReadsOnlyWhatItWouldWrite) {
    std::vector<std::uint8_t> out = {1, 2, 3};
    EXPECT_FALSE(base64_decode("Zg==", false, &out)) << "no padding";
    EXPECT_FALSE(base64_decode("Zh", false, &out)) << "unused bits are not zero";
    EXPECT_FALSE(base64_decode("Z", false, &out)) << "six bits are no byte";
    EXPECT_FALSE(base64_decode("Zm9v ", false, &out));
    EXPECT_FALSE(base64_decode("+/+/", true, &out)) << "the other alphabet";
    EXPECT_FALSE(base64_decode("-_-_", false, &out)) << "the other alphabet";
    EXPECT_FALSE(base64_decode(std::string_view("Zm9\0", 4), false, &out)) << "a NUL";
    EXPECT_EQ(out, (std::vector<std::uint8_t>{1, 2, 3})) << "a refusal leaves the output alone";
}

}  // namespace
}  // namespace security
}  // namespace webhmi
