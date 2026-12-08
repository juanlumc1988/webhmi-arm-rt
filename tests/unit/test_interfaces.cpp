// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The versions of the release and the freeze of the interfaces (docs/adr/0009). Two promises are
// held here: that the product and its four interfaces say the same thing about their versions
// wherever they say it, and that a document of an interface cannot change while its version stays
// the same. Both read the files as they are shipped, from the source tree.

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "interface_lock.h"
#include "webhmi/bridge/contract.h"
#include "webhmi/core/version.h"
#include "webhmi/telemetry/frame.h"

namespace fs = std::filesystem;
using nlohmann::json;
using webhmi::testing_support::canonical_header;
using webhmi::testing_support::canonical_json;
using webhmi::testing_support::compare;
using webhmi::testing_support::freeze_problem;
using webhmi::testing_support::newer_entry_problem;
using webhmi::testing_support::parse_semver;
using webhmi::testing_support::SemVer;
using webhmi::testing_support::sha256_hex;

namespace {

const fs::path kRoot = WEBHMI_SOURCE_DIR;

std::string read_file(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path.string());
    }
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

json read_json(const fs::path& path) {
    return json::parse(read_file(path));
}

SemVer product() {
    SemVer v;
    EXPECT_TRUE(parse_semver(webhmi::version(), true, &v)) << webhmi::version();
    return v;
}

// One interface of ADR-0009 section 2: where its document is, how its version is written, and the
// version it declares.
struct Interface {
    const char* name;
    const char* document;
    bool with_patch;
};

const Interface kHttpApi       = {"http-api", "docs/api/openapi.json", true};
const Interface kWebSocket     = {"websocket", "docs/api/telemetry-websocket.json", true};
const Interface kConfiguration = {"configuration", "docs/config/webhmi-config.schema.json", true};
const Interface kBridge        = {"bridge", "include/webhmi/bridge/contract.h", false};
const std::vector<Interface> kInterfaces = {kHttpApi, kWebSocket, kConfiguration, kBridge};

// What the document says its version is. The bridge's is in code, and the header is held to it by
// the digest: the constants are part of the text that is hashed.
std::string declared_version(const Interface& which) {
    const std::string name = which.name;
    if (name == kBridge.name) {
        return std::to_string(webhmi::bridge::kVersionMajor) + "." +
               std::to_string(webhmi::bridge::kVersionMinor);
    }
    const json document = read_json(kRoot / which.document);
    return name == kConfiguration.name ? document.at("version").get<std::string>()
                                       : document.at("info").at("version").get<std::string>();
}

std::string digest_of(const Interface& which) {
    const std::string name = which.name;
    if (name == kBridge.name) {
        return sha256_hex(canonical_header(read_file(kRoot / which.document)));
    }
    return sha256_hex(canonical_json(read_json(kRoot / which.document)));
}

SemVer version_of(const Interface& which) {
    SemVer v;
    const std::string text = declared_version(which);
    EXPECT_TRUE(parse_semver(text, which.with_patch, &v)) << which.name << ": " << text;
    return v;
}

json read_lock() {
    return read_json(kRoot / "docs/interfaces.lock.json");
}

}  // namespace

// ---- The pieces of the freeze, on their own ---------------------------------

TEST(InterfaceVersionText, ASemanticVersionIsExactlyItsParts) {
    SemVer v;
    ASSERT_TRUE(parse_semver("1.2.3", true, &v));
    EXPECT_EQ(v.major, 1U);
    EXPECT_EQ(v.minor, 2U);
    EXPECT_EQ(v.patch, 3U);
    ASSERT_TRUE(parse_semver("10.0.999999999", true, &v));
    EXPECT_EQ(v.patch, 999999999U);
    ASSERT_TRUE(parse_semver("1.0", false, &v));
    EXPECT_EQ(v.major, 1U);
    EXPECT_EQ(v.minor, 0U);

    for (const char* bad :
         {"", "1", "1.2", "1.2.3.4", "1.2.", ".1.2", "1..2", "01.2.3", "1.02.3", "1.2.03", "1.2.x",
          "v1.2.3", "1.2.3 ", " 1.2.3", "1.2.3-rc1", "1000000000.0.0", "-1.2.3"}) {
        EXPECT_FALSE(parse_semver(bad, true, &v)) << "'" << bad << "'";
    }
    for (const char* bad : {"1.2.3", "1", "1.", "1.0 ", "a.b"}) {
        EXPECT_FALSE(parse_semver(bad, false, &v)) << "'" << bad << "'";
    }
}

TEST(InterfaceVersionText, VersionsAreOrderedByMajorThenMinorThenPatch) {
    const auto v = [](const char* text) {
        SemVer out;
        EXPECT_TRUE(parse_semver(text, true, &out)) << text;
        return out;
    };
    EXPECT_EQ(compare(v("1.2.3"), v("1.2.3")), 0);
    EXPECT_LT(compare(v("1.2.3"), v("1.2.4")), 0);
    EXPECT_LT(compare(v("1.2.9"), v("1.3.0")), 0);
    EXPECT_LT(compare(v("1.9.9"), v("2.0.0")), 0);
    EXPECT_GT(compare(v("1.10.0"), v("1.9.0")), 0);  // numbers, not text
    EXPECT_GT(compare(v("2.0.0"), v("1.99.99")), 0);
}

TEST(InterfaceCanonicalForm, AJsonDocumentDoesNotDependOnItsLayoutOrItsKeyOrder) {
    const json a = json::parse(R"({"b": [1, 2, {"y": 1, "x": 2}], "a": "text"})");
    const json b = json::parse("{\n  \"a\":\"text\",\n\t\"b\":[1,2,{\"x\":2,\"y\":1}]\n}");
    EXPECT_EQ(canonical_json(a), canonical_json(b));
    EXPECT_EQ(sha256_hex(canonical_json(a)), sha256_hex(canonical_json(b)));
}

TEST(InterfaceCanonicalForm, AJsonDocumentDoesDependOnWhatItSays) {
    const std::string base = canonical_json(json::parse(R"({"a": "text", "n": [1, 2]})"));
    EXPECT_NE(base, canonical_json(json::parse(R"({"a": "texT", "n": [1, 2]})")));
    EXPECT_NE(base,
              canonical_json(json::parse(R"({"a": "text", "n": [2, 1]})")));  // order of an array
    EXPECT_NE(base, canonical_json(json::parse(R"({"a": "text", "n": [1, 2], "c": 0})")));
    EXPECT_NE(base, canonical_json(json::parse(R"({"a": "text", "n": [1]})")));
}

TEST(InterfaceCanonicalForm, AHeaderDoesNotDependOnItsCommentsOrItsLayout) {
    const std::string plain = canonical_header(
        "constexpr std::uint16_t kVersionMajor = 1;\nconstexpr std::uint16_t kVersionMinor = 0;\n");
    const std::string dressed =
        canonical_header("// A note.\n"
                         "constexpr   std::uint16_t\tkVersionMajor=1;   // trailing\n"
                         "/* a block\n   comment */\n"
                         "constexpr std::uint16_t kVersionMinor =\n    0;\n");
    EXPECT_EQ(plain, dressed);
    EXPECT_EQ(plain,
              "constexpr std::uint16_t kVersionMajor=1;constexpr std::uint16_t kVersionMinor=0;");
}

TEST(InterfaceCanonicalForm, AHeaderDoesDependOnWhatItDeclares) {
    const std::string base = canonical_header("constexpr int kA = 1;\nstruct S { int a; };\n");
    EXPECT_NE(base, canonical_header("constexpr int kA = 2;\nstruct S { int a; };\n"));
    EXPECT_NE(base, canonical_header("constexpr int kB = 1;\nstruct S { int a; };\n"));
    EXPECT_NE(base, canonical_header("constexpr int kA = 1;\nstruct S { long a; };\n"));
    EXPECT_NE(base, canonical_header("constexpr int kA = 1;\nstruct S { int a; int b; };\n"));
    // Two words are never run together, and one is never split.
    EXPECT_NE(canonical_header("unsigned int x;"), canonical_header("unsignedint x;"));
    EXPECT_NE(canonical_header("a b"), canonical_header("ab"));
}

TEST(InterfaceCanonicalForm, ALiteralKeepsItsSlashesItsSpacesAndItsEscapes) {
    EXPECT_EQ(canonical_header("static_assert(x, \"a // b  c\");  // gone"),
              "static_assert(x,\"a // b  c\");");
    EXPECT_NE(canonical_header("m(\"a  b\");"), canonical_header("m(\"a b\");"));
    EXPECT_EQ(canonical_header("c = '\\'' ; // gone"), "c='\\'';");
    EXPECT_EQ(canonical_header("m(\"unterminated"), "m(\"unterminated");
}

TEST(InterfaceDigest, IsTheSha256OfTheCanonicalText) {
    // Published vectors (FIPS 180-4): the digest is of the bytes, in lower case hex.
    EXPECT_EQ(sha256_hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(sha256_hex("abc"),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(InterfaceFreeze, ADocumentThatChangedWithItsVersionUnchangedIsFoundOut) {
    const json lock = json::parse(R"({"versions": {"1.0.0": "aaaa", "1.1.0": "bbbb"}})");
    EXPECT_EQ(freeze_problem(lock, "x", "1.1.0", "bbbb"), "");
    EXPECT_EQ(freeze_problem(lock, "x", "1.0.0", "aaaa"), "");

    const std::string changed = freeze_problem(lock, "x", "1.1.0", "cccc");
    EXPECT_NE(changed.find("changed and its version, 1.1.0, did not"), std::string::npos)
        << changed;
    EXPECT_NE(changed.find("bbbb"), std::string::npos) << changed;
    EXPECT_NE(changed.find("cccc"), std::string::npos) << changed;

    const std::string unfrozen = freeze_problem(lock, "x", "1.2.0", "dddd");
    EXPECT_NE(unfrozen.find("does not hold"), std::string::npos) << unfrozen;
    EXPECT_NE(unfrozen.find("\"1.2.0\": \"dddd\""), std::string::npos) << unfrozen;  // what to add

    EXPECT_NE(freeze_problem(json::object(), "x", "1.0.0", "a"), "");
    EXPECT_NE(freeze_problem(json::parse(R"({"versions": {"1.0.0": 5}})"), "x", "1.0.0", "a"), "");
}

TEST(InterfaceFreeze, AnEntryForAVersionThatDoesNotExistYetIsFoundOut) {
    SemVer current;
    ASSERT_TRUE(parse_semver("1.1.0", true, &current));
    EXPECT_EQ(newer_entry_problem(json::parse(R"({"versions": {"1.0.0": "a", "1.1.0": "b"}})"), "x",
                                  current, true),
              "");
    EXPECT_NE(
        newer_entry_problem(json::parse(R"({"versions": {"1.2.0": "a"}})"), "x", current, true),
        "");
    EXPECT_NE(newer_entry_problem(json::parse(R"({"versions": {"one": "a"}})"), "x", current, true),
              "");
    // The bridge's versions have no patch.
    ASSERT_TRUE(parse_semver("1.0", false, &current));
    EXPECT_NE(
        newer_entry_problem(json::parse(R"({"versions": {"1.0.0": "a"}})"), "x", current, false),
        "");
}

// ---- The lock holds every interface as it is now -----------------------------

TEST(InterfaceLock, NamesTheInterfacesAndTheDocumentsItFreezesAndNothingElse) {
    const json lock = read_lock();
    ASSERT_TRUE(lock.at("interfaces").is_object());
    EXPECT_EQ(lock.at("interfaces").size(), kInterfaces.size());
    for (const Interface& which : kInterfaces) {
        ASSERT_TRUE(lock.at("interfaces").contains(which.name)) << which.name;
        EXPECT_EQ(lock.at("interfaces").at(which.name).at("document").get<std::string>(),
                  which.document);
        EXPECT_TRUE(fs::exists(kRoot / which.document)) << which.document;
    }
}

TEST(InterfaceLock, FreezesEachInterfaceAsItIsNow) {
    const json lock = read_lock();
    for (const Interface& which : kInterfaces) {
        const std::string problem = freeze_problem(lock.at("interfaces").at(which.name), which.name,
                                                   declared_version(which), digest_of(which));
        EXPECT_EQ(problem, "");
    }
}

TEST(InterfaceLock, HoldsNothingNewerThanTheDocumentsAndNoDigestThatIsNotOne) {
    const json lock = read_lock();
    const std::regex digest("^[0-9a-f]{64}$");
    for (const Interface& which : kInterfaces) {
        const json& entry = lock.at("interfaces").at(which.name);
        EXPECT_EQ(newer_entry_problem(entry, which.name, version_of(which), which.with_patch), "");
        for (const auto& version : entry.at("versions").items()) {
            ASSERT_TRUE(version.value().is_string()) << which.name << " " << version.key();
            EXPECT_TRUE(std::regex_match(version.value().get<std::string>(), digest))
                << which.name << " " << version.key();
        }
    }
}

// ---- The versions agree -------------------------------------------------------

TEST(ReleaseVersions, TheProductIsASemanticVersionOfThreeNumbers) {
    SemVer v;
    EXPECT_TRUE(parse_semver(webhmi::version(), true, &v)) << webhmi::version();
}

TEST(ReleaseVersions, TheFrontEndCarriesTheProductVersion) {
    const json package = read_json(kRoot / "web/package.json");
    EXPECT_EQ(package.at("version").get<std::string>(), webhmi::version());
    const json lockfile = read_json(kRoot / "web/package-lock.json");
    EXPECT_EQ(lockfile.at("version").get<std::string>(), webhmi::version());
    EXPECT_EQ(lockfile.at("packages").at("").at("version").get<std::string>(), webhmi::version());
}

TEST(ReleaseVersions, TheNewestSectionOfTheChangelogIsTheProductVersion) {
    const std::string text = read_file(kRoot / "CHANGELOG.md");
    const std::regex heading(R"(^## \[(\d+\.\d+\.\d+)\] - \d{4}-\d{2}-\d{2}$)");
    const std::regex any_version(R"(^## \[\d)");
    std::istringstream lines(text);
    std::string line;
    std::string first;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::smatch match;
        if (std::regex_search(line, any_version)) {
            ASSERT_TRUE(std::regex_match(line, match, heading))
                << "a version section is '## [x.y.z] - YYYY-MM-DD': " << line;
            first = match[1].str();
            break;
        }
    }
    EXPECT_EQ(first, webhmi::version());
}

TEST(ReleaseVersions, TheHttpApiMajorIsTheOneOfEveryPathAndOfTheVersionEndpoint) {
    const json spec          = read_json(kRoot / kHttpApi.document);
    const std::string prefix = "/api/v" + std::to_string(version_of(kHttpApi).major) + "/";
    for (const auto& path : spec.at("paths").items()) {
        EXPECT_EQ(path.key().rfind(prefix, 0), 0U) << path.key() << " is not under " << prefix;
    }
    const json api = spec.at("components").at("schemas").at("Version").at("properties").at("api");
    ASSERT_EQ(api.at("enum").size(), 1U);
    EXPECT_EQ(api.at("enum").at(0).get<std::string>(),
              "v" + std::to_string(version_of(kHttpApi).major));
}

TEST(ReleaseVersions, TheWebSocketMajorIsTheVersionOnTheWire) {
    EXPECT_EQ(version_of(kWebSocket).major,
              static_cast<unsigned>(webhmi::telemetry::kProtocolVersion));
    const json spec      = read_json(kRoot / kWebSocket.document);
    std::size_t messages = 0;
    for (const auto& schema : spec.at("components").at("schemas").items()) {
        if (!schema.value().contains("properties")) {
            continue;
        }
        const json& properties = schema.value().at("properties");
        if (properties.contains("v")) {
            ++messages;
            ASSERT_EQ(properties.at("v").at("enum").size(), 1U) << schema.key();
            EXPECT_EQ(properties.at("v").at("enum").at(0).get<unsigned>(),
                      version_of(kWebSocket).major)
                << schema.key();
        }
    }
    EXPECT_GE(messages, 3U);  // the telemetry, the error and the client's messages say it
}

TEST(ReleaseVersions, NoInterfaceIsNewerThanTheProductAndNoneHasAMajorAboveIt) {
    for (const Interface& which : kInterfaces) {
        const SemVer v = version_of(which);
        EXPECT_LE(compare(v, product()), 0) << which.name << " " << declared_version(which)
                                            << " is newer than the product " << webhmi::version();
        EXPECT_LE(v.major, product().major) << which.name;
    }
}
