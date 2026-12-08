// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The inventory of what this project fetches or bundles that is not its own (docs/adr/0009,
// section 6, licenses/inventory.json), held to the places where those things are named: the pins of
// cmake/WebhmiDependencies.cmake, the dependencies of the front end and their lockfile, the licence
// texts of the sources that are fetched, and what the packages hold. An inventory that has drifted
// from them says a licence that is not the one of what is shipped, which is the thing it is for.

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace fs = std::filesystem;
using nlohmann::json;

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

const json& components() {
    static const json inventory = read_json(kRoot / "licenses/inventory.json");
    return inventory.at("components");
}

// The components that a tool fetched ("cmake" or "npm"), by id.
std::map<std::string, json> fetched_by(const std::string& tool) {
    std::map<std::string, json> found;
    for (const json& component : components()) {
        if (component.at("fetched_by").get<std::string>() == tool) {
            found[component.at("id").get<std::string>()] = component;
        }
    }
    return found;
}

std::string without_git_suffix(std::string url) {
    const std::string suffix = ".git";
    if (url.size() > suffix.size() &&
        url.compare(url.size() - suffix.size(), suffix.size(), suffix) == 0) {
        url.erase(url.size() - suffix.size());
    }
    return url;
}

struct Pin {
    std::string repository;
    std::string tag;
    std::string commit;
};

// What cmake/WebhmiDependencies.cmake pins: `webhmi_declare(<name> <repository> <tag> <commit>)`.
std::map<std::string, Pin> declared_pins() {
    const std::string text = read_file(kRoot / "cmake/WebhmiDependencies.cmake");
    const std::regex declaration(
        R"(webhmi_declare\(\s*([A-Za-z0-9_]+)\s+(\S+)\s+(\S+)\s+([0-9a-f]{40})\s*\))");
    std::map<std::string, Pin> pins;
    for (std::sregex_iterator it(text.begin(), text.end(), declaration), end; it != end; ++it) {
        pins[(*it)[1].str()] = Pin{(*it)[2].str(), (*it)[3].str(), (*it)[4].str()};
    }
    return pins;
}

const std::set<std::string> kRoles = {"compiled into webhmid", "bundled into the front end",
                                      "tests only", "build tool", "comparison only"};
// What may be in a package: all permissive, none of them a licence that asks the project to
// change its own (D1).
const std::set<std::string> kShippable = {"MIT", "BSD-2-Clause", "BSD-3-Clause", "ISC",
                                          "Apache-2.0"};

bool is_shipped_role(const std::string& role) {
    return role == "compiled into webhmid" || role == "bundled into the front end";
}

}  // namespace

TEST(Licences, EveryEntryIsCompleteAndIdsAreUnique) {
    ASSERT_TRUE(components().is_array());
    std::set<std::string> seen;
    for (const json& c : components()) {
        const std::string id = c.at("id").get<std::string>();
        EXPECT_TRUE(seen.insert(id).second) << id << " is listed twice";
        for (const char* field : {"name", "version", "source", "license", "role"}) {
            ASSERT_TRUE(c.at(field).is_string()) << id << "." << field;
            EXPECT_FALSE(c.at(field).get<std::string>().empty()) << id << "." << field;
        }
        const std::string tool = c.at("fetched_by").get<std::string>();
        EXPECT_TRUE(tool == "cmake" || tool == "npm") << id;
        const std::string role = c.at("role").get<std::string>();
        EXPECT_EQ(kRoles.count(role), 1U) << id << ": '" << role << "'";
        ASSERT_TRUE(c.at("shipped").is_boolean()) << id;
        EXPECT_EQ(c.at("shipped").get<bool>(), is_shipped_role(role))
            << id << ": it is shipped exactly when its role says it is in the programs or the page";
        EXPECT_EQ(c.contains("tag") && c.contains("commit"), tool == "cmake") << id;
    }
}

TEST(Licences, EveryDependencyThatCMakeFetchesIsInTheInventoryAtItsPin) {
    const std::map<std::string, Pin> pins         = declared_pins();
    const std::map<std::string, json> inventoried = fetched_by("cmake");
    ASSERT_GE(pins.size(), 4U) << "the declarations were not found: has the format of "
                                  "webhmi_declare changed?";
    for (const auto& pin : pins) {
        const auto found = inventoried.find(pin.first);
        ASSERT_NE(found, inventoried.end())
            << pin.first << " is fetched and is not in the inventory";
        const json& c = found->second;
        EXPECT_EQ(c.at("tag").get<std::string>(), pin.second.tag) << pin.first;
        EXPECT_EQ(c.at("commit").get<std::string>(), pin.second.commit) << pin.first;
        EXPECT_EQ(c.at("source").get<std::string>(), without_git_suffix(pin.second.repository))
            << pin.first;
        const std::string tag = pin.second.tag;
        EXPECT_EQ(c.at("version").get<std::string>(), tag.rfind('v', 0) == 0 ? tag.substr(1) : tag)
            << pin.first;
    }
    for (const auto& entry : inventoried) {
        EXPECT_EQ(pins.count(entry.first), 1U)
            << entry.first << " is in the inventory and is no longer fetched";
    }
}

TEST(Licences, EveryDependencyOfTheFrontEndIsInTheInventoryWithTheLicenceOfItsLockfile) {
    const json package                            = read_json(kRoot / "web/package.json");
    const json lockfile                           = read_json(kRoot / "web/package-lock.json");
    const std::map<std::string, json> inventoried = fetched_by("npm");

    std::map<std::string, std::string> wanted;  // name -> version, runtime and development
    for (const char* group : {"dependencies", "devDependencies"}) {
        for (const auto& dependency : package.at(group).items()) {
            wanted[dependency.key()] = dependency.value().get<std::string>();
        }
    }
    ASSERT_FALSE(wanted.empty());
    for (const auto& dependency : wanted) {
        const auto found = inventoried.find(dependency.first);
        ASSERT_NE(found, inventoried.end())
            << dependency.first << " is a dependency of the front end and is not in the inventory";
        const json& c = found->second;
        EXPECT_EQ(c.at("version").get<std::string>(), dependency.second) << dependency.first;
        const json& locked = lockfile.at("packages").at("node_modules/" + dependency.first);
        EXPECT_EQ(locked.at("version").get<std::string>(), dependency.second) << dependency.first;
        EXPECT_EQ(c.at("license").get<std::string>(), locked.at("license").get<std::string>())
            << dependency.first << ": the lockfile says another licence";
    }
    for (const auto& entry : inventoried) {
        EXPECT_EQ(wanted.count(entry.first), 1U)
            << entry.first << " is in the inventory and is no longer a dependency";
    }
}

TEST(Licences, WhatIsShippedHasItsLicenceTextAndNothingElseDoes) {
    for (const json& c : components()) {
        const std::string id = c.at("id").get<std::string>();
        if (!c.at("shipped").get<bool>()) {
            EXPECT_FALSE(c.contains("license_file"))
                << id << " is not shipped, so it has no text here";
            continue;
        }
        EXPECT_EQ(kShippable.count(c.at("license").get<std::string>()), 1U)
            << id << ": " << c.at("license").get<std::string>() << " cannot be in a package";
        const fs::path file = kRoot / c.at("license_file").get<std::string>();
        ASSERT_TRUE(fs::exists(file)) << file;
        const std::string text = read_file(file);
        EXPECT_NE(text.find("Copyright"), std::string::npos) << id << " has no copyright line";
        EXPECT_NE(text.find("Permission is hereby granted"), std::string::npos) << id;
        const std::string how = c.at("license_text").get<std::string>();
        EXPECT_TRUE(how == "whole" || how == "head") << id;
    }
}

TEST(Licences, TheLicenceTextOfWhatIsFetchedIsTheOneOfItsSources) {
    struct Source {
        const char* id;
        const char* directory;  // where FetchContent put it
    };
    const std::vector<Source> sources = {
        {"nlohmann_json", WEBHMI_NLOHMANN_JSON_SOURCE_DIR},
#ifdef WEBHMI_HTTPLIB_SOURCE_DIR
        {"httplib", WEBHMI_HTTPLIB_SOURCE_DIR},
#endif
    };
    const std::map<std::string, json> inventoried = fetched_by("cmake");
    for (const Source& source : sources) {
        const json& c = inventoried.at(source.id);
        ASSERT_TRUE(c.at("shipped").get<bool>()) << source.id;
        const std::string ours = read_file(kRoot / c.at("license_file").get<std::string>());
        const std::string theirs =
            read_file(fs::path(source.directory) / c.at("upstream_license").get<std::string>());
        EXPECT_EQ(ours, theirs)
            << source.id << ": the licence text of " << c.at("tag").get<std::string>()
            << " is not the one in licenses/ (a new version, a new copyright line?)";
    }
}

TEST(Licences, MongooseIsInTheInventoryAsNeverShippedAndNothingThatInstallsNamesIt) {
    const std::map<std::string, json> fetched = fetched_by("cmake");
    const json& mongoose                      = fetched.at("mongoose");
    EXPECT_FALSE(mongoose.at("shipped").get<bool>());
    EXPECT_EQ(mongoose.at("role").get<std::string>(), "comparison only");
    EXPECT_NE(mongoose.at("license").get<std::string>().find("GPL"), std::string::npos);
    EXPECT_FALSE(mongoose.contains("license_file"));

    // A build that has it refuses to install, and nothing that is installed is named after it.
    const std::string packaging = read_file(kRoot / "cmake/WebhmiPackaging.cmake");
    EXPECT_NE(packaging.find("if(WEBHMI_WITH_MONGOOSE)"), std::string::npos);
    EXPECT_NE(packaging.find("never installed or packaged"), std::string::npos);
    const std::regex install_statement(R"(install\([^)]*\))", std::regex::icase);
    for (std::sregex_iterator it(packaging.begin(), packaging.end(), install_statement), end;
         it != end; ++it) {
        EXPECT_EQ(it->str().find("mongoose"), std::string::npos) << it->str();
    }
    const std::string manifest = read_file(kRoot / "tests/package/manifest.txt");
    EXPECT_EQ(manifest.find("mongoose"), std::string::npos);
}

TEST(Licences, EveryFileOfTheLicencesDirectoryIsInstalledAndInTheManifest) {
    std::set<std::string> in_directory;
    for (const auto& entry : fs::recursive_directory_iterator(kRoot / "licenses")) {
        if (entry.is_regular_file()) {
            in_directory.insert("usr/share/doc/webhmi/licenses/" +
                                fs::relative(entry.path(), kRoot / "licenses").generic_string());
        }
    }
    std::set<std::string> in_manifest;
    std::istringstream lines(read_file(kRoot / "tests/package/manifest.txt"));
    const std::string prefix = "usr/share/doc/webhmi/licenses/";
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(prefix, 0) == 0) {
            in_manifest.insert(line);
        }
    }
    EXPECT_EQ(in_directory, in_manifest);
    const std::string packaging = read_file(kRoot / "cmake/WebhmiPackaging.cmake");
    EXPECT_NE(packaging.find("licenses/\" DESTINATION ${WEBHMI_DOC_DIR}/licenses"),
              std::string::npos);
}

TEST(Licences, TheReadmeOfTheDirectoryNamesWhatIsShippedAtItsVersion) {
    const std::string readme = read_file(kRoot / "licenses/README.md");
    for (const json& c : components()) {
        if (c.at("shipped").get<bool>()) {
            EXPECT_NE(readme.find(c.at("name").get<std::string>()), std::string::npos)
                << c.at("id");
            EXPECT_NE(readme.find(c.at("version").get<std::string>()), std::string::npos)
                << c.at("id");
        }
    }
}
