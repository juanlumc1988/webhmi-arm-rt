// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The systemd units of deploy/ against the resource profiles they are for. The syntax of a unit
// is checked by systemd itself (scripts/verify-units.sh, in CI); what systemd cannot check is
// that the unit means the same as the profile: that the niceness it sets is the profile's, that
// the descriptors and tasks it allows are enough for what the profile asks of the daemon, that a
// smaller profile is never given more than a larger one, and that nothing in them offers the web
// side what it must never have. These tests read the files as they are shipped.

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "webhmi/config/config.h"
#include "webhmi/config/profiles.h"
#include "webhmi/platform/apply_resources.h"

namespace config = webhmi::config;
namespace fs     = std::filesystem;

namespace {

const fs::path kDeploy = fs::path(WEBHMI_SOURCE_DIR) / "deploy";

std::string read_file(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The [Service] section of a unit or a drop-in: each key with every value it was given, in
// order. Comments (# and ;) and other sections are left out.
using Settings = std::map<std::string, std::vector<std::string>>;

Settings read_service(const fs::path& path) {
    Settings settings;
    std::istringstream lines(read_file(path));
    bool in_service = false;
    for (std::string line; std::getline(lines, line);) {
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (line[0] == '[') {
            in_service = line == "[Service]";
            continue;
        }
        const std::size_t equals = line.find('=');
        if (in_service && equals != std::string::npos) {
            settings[line.substr(0, equals)].push_back(line.substr(equals + 1));
        }
    }
    return settings;
}

// The one value of a key, or "<absent>" / "<repeated>" so that a failure says which.
std::string one(const Settings& settings, const std::string& key) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
        return "<absent>";
    }
    return it->second.size() == 1 ? it->second[0] : "<repeated>";
}

bool has(const Settings& settings, const std::string& key) {
    return settings.count(key) != 0;
}

// "48M" as bytes: systemd's K, M and G are powers of 1024. Zero for what is not a size.
std::uint64_t bytes(const std::string& text) {
    if (text.empty() || text.find_first_not_of("0123456789KMG") != std::string::npos) {
        return 0;
    }
    std::uint64_t scale = 1;
    std::string digits  = text;
    switch (text.back()) {
    case 'K':
        scale = std::uint64_t{1} << 10;
        break;
    case 'M':
        scale = std::uint64_t{1} << 20;
        break;
    case 'G':
        scale = std::uint64_t{1} << 30;
        break;
    default:
        break;
    }
    if (scale != 1) {
        digits.pop_back();
    }
    return digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos
               ? 0
               : std::stoull(digits) * scale;
}

std::uint64_t number(const Settings& settings, const std::string& key) {
    const std::string value = one(settings, key);
    return value.find_first_not_of("0123456789") == std::string::npos && !value.empty()
               ? std::stoull(value)
               : 0;
}

fs::path unit_path(const std::string& profile) {
    return kDeploy / "systemd" / ("webhmid-" + profile + ".service");
}

// The profiles from the largest to the smallest, which is how they are meant to be ordered.
const std::vector<std::string> kLargestFirst = {"dedicated", "shared", "minimal"};

}  // namespace

TEST(DeployUnits, ThereIsOneUnitForEachProfileAndNoOtherUnit) {
    const std::vector<std::string> profiles = config::profile_names();
    std::set<std::string> shipped;
    for (const auto& entry : fs::directory_iterator(kDeploy / "systemd")) {
        if (entry.path().extension() == ".service") {
            shipped.insert(entry.path().filename().string());
        }
    }
    std::set<std::string> expected;
    for (const std::string& profile : profiles) {
        expected.insert("webhmid-" + profile + ".service");
    }
    EXPECT_EQ(shipped, expected) << "scripts/verify-units.sh checks every unit that is there; this "
                                    "makes sure each one is also held to its profile";
    // And the list used below is the list of profiles.
    EXPECT_EQ(std::set<std::string>(kLargestFirst.begin(), kLargestFirst.end()),
              std::set<std::string>(profiles.begin(), profiles.end()));
}

TEST(DeployUnits, EachUnitRunsItsOwnProfileWithTheConfigurationFileOfTheImage) {
    for (const std::string& profile : kLargestFirst) {
        const Settings unit = read_service(unit_path(profile));
        EXPECT_EQ(one(unit, "ExecStart"),
                  "/usr/bin/webhmid --profile " + profile + " --config /etc/webhmi/webhmi.json")
            << profile;
        EXPECT_EQ(one(unit, "User"), "webhmi") << profile << ": not root";
        EXPECT_EQ(one(unit, "Group"), "webhmi") << profile;
    }
}

TEST(DeployUnits, TheNicenessIsTheProfilesAndNeverAboveNormal) {
    for (const std::string& profile : kLargestFirst) {
        const config::Config c = config::load_profile(profile).config;
        const Settings unit    = read_service(unit_path(profile));
        EXPECT_EQ(one(unit, "Nice"), std::to_string(c.resources.nice)) << profile;
    }
}

TEST(DeployUnits, TheRoomTheDaemonNeedsIsLeftAndNotMuchMoreThanThat) {
    for (const std::string& profile : kLargestFirst) {
        const config::Config c = config::load_profile(profile).config;
        const Settings unit    = read_service(unit_path(profile));

        // The daemon lowers its own limit to this; it cannot raise it past the unit's, so a
        // unit that gives less than that leaves the connections without descriptors.
        const std::uint64_t descriptors =
            c.server.max_connections + webhmi::platform::kReservedDescriptors;
        EXPECT_GE(number(unit, "LimitNOFILE"), descriptors) << profile;
        EXPECT_LE(number(unit, "LimitNOFILE"), 4 * descriptors)
            << profile << ": a limit far above the need is no limit";

        // The serving threads, one for each WebSocket connection admitted (they hold a thread
        // each), the one that listens, the telemetry pump and the main one.
        const std::uint64_t tasks = c.server.threads + c.telemetry.max_websockets + 3;
        EXPECT_GE(number(unit, "TasksMax"), tasks) << profile << ": the daemon could not start";
        EXPECT_LE(number(unit, "TasksMax"), 4 * tasks) << profile;

        // About five times what the daemon measured resident, idle (5.4 MB), and well under
        // what a small board has.
        EXPECT_GE(bytes(one(unit, "MemoryMax")), std::uint64_t{32} << 20) << profile;
        EXPECT_LE(bytes(one(unit, "MemoryMax")), std::uint64_t{256} << 20) << profile;
    }
}

TEST(DeployUnits, ASmallerProfileIsNeverGivenMoreThanALargerOne) {
    std::vector<Settings> units;
    units.reserve(kLargestFirst.size());
    for (const std::string& profile : kLargestFirst) {
        units.push_back(read_service(unit_path(profile)));
    }
    for (std::size_t i = 1; i < units.size(); ++i) {
        const std::string pair = kLargestFirst[i - 1] + " > " + kLargestFirst[i];
        EXPECT_GT(bytes(one(units[i - 1], "MemoryMax")), bytes(one(units[i], "MemoryMax"))) << pair;
        EXPECT_GT(number(units[i - 1], "TasksMax"), number(units[i], "TasksMax")) << pair;
        EXPECT_GT(number(units[i - 1], "LimitNOFILE"), number(units[i], "LimitNOFILE")) << pair;
        EXPECT_GT(number(units[i - 1], "CPUWeight"), number(units[i], "CPUWeight")) << pair;
        EXPECT_LT(number(units[i - 1], "Nice"), number(units[i], "Nice"))
            << pair << ": the smaller one is the nicer";
    }
    // The CPU a unit may use in all: nothing for the profile with cores to spare, and a share of
    // one CPU for the others, the smaller the profile the smaller the share.
    EXPECT_FALSE(has(units[0], "CPUQuota")) << "dedicated";
    EXPECT_EQ(one(units[1], "CPUQuota"), "100%");
    EXPECT_EQ(one(units[2], "CPUQuota"), "25%");
}

TEST(DeployUnits, EveryUnitRunsWithTheLeastPrivilegeAndAsksForNoRealTime) {
    const std::map<std::string, std::string> required = {
        {"NoNewPrivileges", "yes"},
        {"CapabilityBoundingSet", ""},
        {"ProtectSystem", "strict"},
        {"ProtectHome", "yes"},
        {"PrivateTmp", "yes"},
        {"ProtectKernelTunables", "yes"},
        {"ProtectKernelModules", "yes"},
        {"ProtectControlGroups", "yes"},
        {"RestrictAddressFamilies", "AF_INET AF_INET6 AF_UNIX"},
        {"RestrictRealtime", "yes"},
        {"LockPersonality", "yes"},
        {"SystemCallArchitectures", "native"},
    };
    for (const std::string& profile : kLargestFirst) {
        const Settings unit = read_service(unit_path(profile));
        for (const auto& [key, value] : required) {
            EXPECT_EQ(one(unit, key), value) << profile << ": " << key;
        }
        // What the web side must never have: a real-time policy or a priority above normal,
        // or a capability it would not need.
        EXPECT_FALSE(has(unit, "CPUSchedulingPolicy")) << profile;
        EXPECT_FALSE(has(unit, "CPUSchedulingPriority")) << profile;
        EXPECT_FALSE(has(unit, "AmbientCapabilities")) << profile;
        EXPECT_NE(one(unit, "User"), "root") << profile;
    }
}

TEST(DeployUnits, EveryUnitIsHardenedAsFarAsTheDaemonAllows) {
    // What docs/adr/0008 section 7 says and the unit's comment explains, line by line, so that a
    // directive taken out (or turned into a no) is a test that fails and not a number that goes up
    // in a score nobody looks at.
    const std::map<std::string, std::string> required = {
        {"UMask", "0077"},
        {"ProtectClock", "yes"},
        {"ProtectHostname", "yes"},
        {"ProtectKernelLogs", "yes"},
        {"ProtectProc", "invisible"},
        {"ProcSubset", "pid"},
        {"RestrictNamespaces", "yes"},
        {"RestrictSUIDSGID", "yes"},
        {"MemoryDenyWriteExecute", "yes"},
        {"DevicePolicy", "closed"},
        {"SystemCallFilter", "@system-service"},
        {"SystemCallErrorNumber", "EPERM"},
        {"IPAddressDeny", "any"},
        {"IPAddressAllow", "localhost"},
        {"LogsDirectory", "webhmi"},
        {"LogsDirectoryMode", "0750"},
    };
    for (const std::string& profile : kLargestFirst) {
        const Settings unit = read_service(unit_path(profile));
        for (const auto& [key, value] : required) {
            EXPECT_EQ(one(unit, key), value) << profile << ": " << key;
        }
        // The two that would stop the daemon from reaching the real-time side: the bridge is a file
        // of the shared /dev/shm, which a private /dev has no part in, and the daemon must see the
        // users that own it.
        EXPECT_FALSE(has(unit, "PrivateDevices")) << profile;
        EXPECT_FALSE(has(unit, "PrivateUsers")) << profile;
        // A filter that is a deny list, or has a call added back, is not the one that was traced.
        EXPECT_EQ(unit.at("SystemCallFilter").size(), 1U) << profile;
        EXPECT_FALSE(has(unit, "ReadWritePaths"))
            << profile << ": only the log directory is written";
    }
}

TEST(DeployUnits, TheDropInForAProxyOnAnotherHostOnlyAddsAnAddress) {
    const Settings drop_in =
        read_service(kDeploy / "systemd" / "examples" / "proxy-on-another-host.conf");
    ASSERT_EQ(drop_in.size(), 1U) << "it says one thing";
    ASSERT_TRUE(has(drop_in, "IPAddressAllow"));
    ASSERT_EQ(drop_in.at("IPAddressAllow").size(), 1U);
    const std::string address = drop_in.at("IPAddressAllow")[0];
    EXPECT_NE(address, "any");
    EXPECT_NE(address, "0.0.0.0/0") << "that is every address";
    EXPECT_NE(address, "::/0") << "and so is that";
    EXPECT_EQ(address.find(' '), std::string::npos) << "an address, not a list";
    // And it does not undo the deny of the units.
    EXPECT_FALSE(has(drop_in, "IPAddressDeny"));
}

TEST(DeployUnits, TheConfigurationFileOfTheImageIsValidUnderEveryProfile) {
    const std::string text = read_file(kDeploy / "etc" / "webhmi.json");
    ASSERT_FALSE(text.empty());
    for (const std::string& profile : kLargestFirst) {
        // As the unit starts it: the file, with the profile of the command line over it.
        const config::LoadResult loaded = config::load_config(text, profile);
        std::string problems;
        for (const config::Diagnostic& d : loaded.problems) {
            problems += "\n  " + config::format(d);
        }
        EXPECT_TRUE(loaded.ok()) << profile << problems;
        EXPECT_EQ(loaded.config.profile, profile);
        EXPECT_EQ(loaded.config.frontend.static_dir, "/usr/share/webhmi/web") << profile;
        // The record is kept where the unit lets the daemon write: /var/log/<LogsDirectory>.
        const Settings unit = read_service(unit_path(profile));
        EXPECT_EQ(loaded.config.audit.path, "/var/log/" + one(unit, "LogsDirectory") + "/audit.log")
            << profile;
    }
}

TEST(DeployUnits, TheDropInThatSetsCpusSaysTheSameCpusInBothPlaces) {
    const Settings drop_in = read_service(kDeploy / "systemd" / "examples" / "cpu-affinity.conf");
    ASSERT_TRUE(has(drop_in, "CPUAffinity"));
    ASSERT_TRUE(has(drop_in, "AllowedCPUs"));

    // "0 1" and "0-1" are the same CPUs.
    std::set<unsigned> affinity;
    std::istringstream words(one(drop_in, "CPUAffinity"));
    for (unsigned cpu = 0; words >> cpu;) {
        affinity.insert(cpu);
    }
    std::set<unsigned> allowed;
    std::istringstream ranges(one(drop_in, "AllowedCPUs"));
    for (std::string range; std::getline(ranges, range, ',');) {
        const std::size_t dash = range.find('-');
        const unsigned first   = static_cast<unsigned>(std::stoul(range.substr(0, dash)));
        const unsigned last    = dash == std::string::npos
                                     ? first
                                     : static_cast<unsigned>(std::stoul(range.substr(dash + 1)));
        for (unsigned cpu = first; cpu <= last; ++cpu) {
            allowed.insert(cpu);
        }
    }
    EXPECT_FALSE(affinity.empty());
    EXPECT_EQ(affinity, allowed) << "CPUAffinity= is where it starts, AllowedCPUs= what it may do";
}

// The test reads files as text; this one makes sure it reads them right.
TEST(DeployUnits, TheReaderOfUnitsTakesTheServiceSectionAndNothingElse) {
    const fs::path path =
        fs::temp_directory_path() / ("webhmi-unit-test-" + std::to_string(::getpid()));
    {
        std::ofstream out(path);
        out << "# Nice=-20\n[Unit]\nNice=5\n[Service]\n; LimitNOFILE=1\nNice=10\nEnvironment=A=B\n"
               "Environment=C=D\nCapabilityBoundingSet=\n[Install]\nNice=7\n";
    }
    const Settings s = read_service(path);
    fs::remove(path);
    EXPECT_EQ(one(s, "Nice"), "10") << "neither the comment, nor [Unit], nor [Install]";
    EXPECT_FALSE(has(s, "LimitNOFILE"));
    EXPECT_EQ(one(s, "Environment"), "<repeated>");
    EXPECT_EQ(s.at("Environment").size(), 2U);
    EXPECT_EQ(one(s, "CapabilityBoundingSet"), "") << "empty is a value (it drops them all)";
    EXPECT_EQ(one(s, "Missing"), "<absent>");
    EXPECT_EQ(bytes("48M"), std::uint64_t{48} << 20);
    EXPECT_EQ(bytes("2G"), std::uint64_t{2} << 30);
    EXPECT_EQ(bytes("512K"), std::uint64_t{512} << 10);
    EXPECT_EQ(bytes("lots"), 0U);
    EXPECT_EQ(bytes("M"), 0U);
    EXPECT_EQ(bytes(""), 0U);
}
