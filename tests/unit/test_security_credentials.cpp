// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/security/credentials.h"
#include "webhmi/security/password.h"
#include "webhmi/security/role.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "passwd/passwd.h"
#include "temp_tree.h"

namespace webhmi {
namespace security {
namespace {

// One hash for the whole file: 100 000 iterations are what the scheme's floor costs, once.
const PasswordHash& sample() {
    static const PasswordHash hash = [] {
        PasswordHash h;
        EXPECT_TRUE(make_password_hash("correct horse battery", kMinIterations, &h));
        return h;
    }();
    return hash;
}

std::string line(const std::string& name, const std::string& hash, const std::string& role) {
    return name + ":" + hash + ":" + role + "\n";
}

std::string good_hash() {
    return format_password_hash(sample());
}

TEST(PasswordHash, MakeFormatParseVerify) {
    const std::string text = good_hash();
    EXPECT_EQ(text.rfind("pbkdf2-sha256$100000$", 0), 0U);
    PasswordHash back;
    std::string why;
    ASSERT_TRUE(parse_password_hash(text, &back, &why)) << why;
    EXPECT_EQ(back.iterations, kMinIterations);
    EXPECT_EQ(back.salt, sample().salt);
    EXPECT_EQ(format_password_hash(back), text) << "one text for one value";
    EXPECT_TRUE(verify_password("correct horse battery", back));
    EXPECT_FALSE(verify_password("correct horse batterz", back));
    EXPECT_FALSE(verify_password("", back));
    EXPECT_FALSE(verify_password(std::string(kMaxPasswordBytes + 1, 'x'), back));
}

TEST(PasswordHash, TwoHashesOfOnePasswordDifferBySalt) {
    PasswordHash other;
    ASSERT_TRUE(make_password_hash("correct horse battery", kMinIterations, &other));
    EXPECT_NE(other.salt, sample().salt);
    EXPECT_NE(other.hash, sample().hash);
}

TEST(PasswordHash, WillNotMakeWhatItWouldNotRead) {
    PasswordHash h;
    EXPECT_FALSE(make_password_hash("a password", kMinIterations - 1, &h));
    EXPECT_FALSE(make_password_hash("a password", kMaxIterations + 1, &h));
    EXPECT_FALSE(make_password_hash("", kMinIterations, &h));
    EXPECT_FALSE(make_password_hash(std::string(kMaxPasswordBytes + 1, 'x'), kMinIterations, &h));
}

TEST(PasswordHash, ReadsOnlyWhatTheSchemeNeeds) {
    const std::string good = good_hash();
    PasswordHash h;
    std::string why;
    const auto bad = [&](const std::string& text) { return !parse_password_hash(text, &h, &why); };
    EXPECT_TRUE(bad("")) << why;
    EXPECT_TRUE(bad("pbkdf2-sha256$100000$AAAAAAAAAAAAAAAAAAAAAA")) << "three parts";
    EXPECT_TRUE(bad(good + "$x")) << "five parts";
    EXPECT_TRUE(bad("pbkdf2-sha1" + good.substr(13))) << "another scheme";
    EXPECT_TRUE(bad("pbkdf2-sha256$99999" + good.substr(good.find('$', 14)))) << "below the floor";
    EXPECT_TRUE(bad("pbkdf2-sha256$10000001" + good.substr(good.find('$', 14)))) << "above the cap";
    EXPECT_TRUE(bad("pbkdf2-sha256$0100000" + good.substr(good.find('$', 14)))) << "leading zero";
    EXPECT_TRUE(bad("pbkdf2-sha256$+100000" + good.substr(good.find('$', 14)))) << "a sign";
    EXPECT_TRUE(bad("pbkdf2-sha256$1e5" + good.substr(good.find('$', 14)))) << "not decimal";
    EXPECT_TRUE(bad("pbkdf2-sha256$100000$AAAA$" + good.substr(good.rfind('$') + 1)))
        << "short salt";
    EXPECT_TRUE(bad(good.substr(0, good.rfind('$') + 1) + "AAAA")) << "short hash";
    EXPECT_FALSE(bad(good)) << why;
}

TEST(Credentials, ParsesUsersCommentsAndWindowsLineEnds) {
    const std::string text = "# the operators\r\n\r\n" +
                             line("ana", good_hash(), "operator")
                                 .substr(0, line("ana", good_hash(), "operator").size() - 1) +
                             "\r\n" + line("bob.2_x-y", good_hash(), "viewer");
    Credentials c;
    std::string why;
    ASSERT_TRUE(Credentials::parse(text, &c, &why)) << why;
    EXPECT_EQ(c.size(), 2U);
    ASSERT_NE(c.find("ana"), nullptr);
    EXPECT_EQ(c.find("ana")->role, Role::kOperator);
    EXPECT_EQ(c.find("bob.2_x-y")->role, Role::kViewer);
    EXPECT_EQ(c.find("nobody"), nullptr);
    EXPECT_EQ(c.find("Ana"), nullptr) << "names are not folded";
    EXPECT_EQ(c.max_iterations(), kMinIterations);
}

TEST(Credentials, RefusesWhatIsNotAUserAndSaysWhere) {
    Credentials c;
    std::string why;
    const std::string hash = good_hash();
    const auto bad         = [&](const std::string& text) {
        why.clear();
        return !Credentials::parse(text, &c, &why);
    };
    EXPECT_TRUE(bad("")) << "no user";
    EXPECT_TRUE(bad("# only a comment\n"));
    EXPECT_TRUE(bad("ana\n"));
    EXPECT_TRUE(bad("ana:" + hash + "\n")) << "no role";
    EXPECT_TRUE(bad(line("ana", hash, "admin")));
    EXPECT_TRUE(bad(line("Ana", hash, "viewer")));
    EXPECT_TRUE(bad(line("", hash, "viewer")));
    EXPECT_TRUE(bad(line(std::string(33, 'a'), hash, "viewer")));
    EXPECT_TRUE(bad(line("a b", hash, "viewer")));
    EXPECT_TRUE(bad(line("ana", hash + ":x", "viewer")));
    EXPECT_TRUE(bad(line("ana", "plain", "viewer")));
    EXPECT_TRUE(bad(line("ana", hash, "viewer") + line("ana", hash, "operator")));
    EXPECT_NE(why.find("twice"), std::string::npos);
    EXPECT_TRUE(bad("# c\n\nana:x:viewer\n"));
    EXPECT_NE(why.find("line 3"), std::string::npos) << why;
    std::string many;
    for (std::size_t i = 0; i <= kMaxUsers; ++i) {
        many += line("u" + std::to_string(i), hash, "viewer");
    }
    EXPECT_TRUE(bad(many)) << "more than the most";
    EXPECT_TRUE(bad(std::string(kMaxCredentialBytes + 1, '#')));
}

class CredentialsFile : public ::testing::Test {
protected:
    std::string write(const std::string& name, const std::string& text, mode_t mode) {
        const std::string path = tree_.site().string() + "/" + name;
        {
            std::ofstream out(path, std::ios::binary);
            out << text;
        }
        EXPECT_EQ(::chmod(path.c_str(), mode), 0);
        return path;
    }
    testing_support::TempTree tree_;
};

TEST_F(CredentialsFile, LoadsAFileOnlyItsOwnerCanReach) {
    const std::string path = write("users", line("ana", good_hash(), "operator"), 0600);
    Credentials c;
    std::string why;
    EXPECT_TRUE(Credentials::load_file(path, &c, &why)) << why;
    EXPECT_EQ(c.size(), 1U);
    EXPECT_TRUE(
        Credentials::load_file(write("ro", line("ana", good_hash(), "viewer"), 0400), &c, &why))
        << why;
}

TEST_F(CredentialsFile, RefusesAFileOthersCanReach) {
    Credentials c;
    std::string why;
    for (const mode_t mode :
         {static_cast<mode_t>(0640), static_cast<mode_t>(0604), static_cast<mode_t>(0660),
          static_cast<mode_t>(0644), static_cast<mode_t>(0602)}) {
        const std::string path = write("open", line("ana", good_hash(), "viewer"), mode);
        EXPECT_FALSE(Credentials::load_file(path, &c, &why)) << std::oct << mode;
        EXPECT_NE(why.find("chmod 600"), std::string::npos) << why;
    }
}

TEST_F(CredentialsFile, RefusesAMissingFileALinkADirectoryAndAHugeFile) {
    Credentials c;
    std::string why;
    EXPECT_FALSE(Credentials::load_file(tree_.site().string() + "/missing", &c, &why));
    const std::string real = write("real", line("ana", good_hash(), "viewer"), 0600);
    ASSERT_EQ(::symlink(real.c_str(), (tree_.site().string() + "/link").c_str()), 0);
    EXPECT_FALSE(Credentials::load_file(tree_.site().string() + "/link", &c, &why))
        << "a link is not followed";
    EXPECT_FALSE(Credentials::load_file(tree_.site().string(), &c, &why)) << "a directory";
    const std::string huge = write("huge", std::string(kMaxCredentialBytes + 1, '#'), 0600);
    EXPECT_FALSE(Credentials::load_file(huge, &c, &why));
    EXPECT_NE(why.find("larger"), std::string::npos) << why;
}

TEST_F(CredentialsFile, NamesTheFileInTheError) {
    Credentials c;
    std::string why;
    const std::string path = write("bad", "ana:nope:viewer\n", 0600);
    EXPECT_FALSE(Credentials::load_file(path, &c, &why));
    EXPECT_NE(why.find(path), std::string::npos) << why;
    EXPECT_NE(why.find("line 1"), std::string::npos) << why;
}

// ---- webhmi-passwd

passwd::Environment environment() {
    passwd::Environment env;
    env.ask = [](std::string* password, std::ostream&) {
        *password = "typed at the terminal";
        return true;
    };
    env.time_us = [](std::uint32_t iterations) {
        return std::uint64_t{iterations} * 10;
    };  // 10 us each
    return env;
}

int run(const std::vector<std::string>& args, const std::string& input, std::string* out,
        std::string* err, const passwd::Environment& env = environment()) {
    std::istringstream in(input);
    std::ostringstream o;
    std::ostringstream e;
    const int rc = passwd::run(args, in, o, e, env);
    *out         = o.str();
    *err         = e.str();
    return rc;
}

TEST(WebhmiPasswd, MakesALineThatTheDaemonReads) {
    std::string out;
    std::string err;
    ASSERT_EQ(run({"--user", "ana", "--role", "operator", "--iterations", "100000", "--stdin"},
                  "a long enough password\n", &out, &err),
              0)
        << err;
    Credentials c;
    std::string why;
    ASSERT_TRUE(Credentials::parse(out, &c, &why)) << why << "\n" << out;
    ASSERT_NE(c.find("ana"), nullptr);
    EXPECT_EQ(c.find("ana")->role, Role::kOperator);
    EXPECT_TRUE(verify_password("a long enough password", c.find("ana")->hash));
    EXPECT_EQ(out.find("a long enough password"), std::string::npos)
        << "the password is not echoed";
}

TEST(WebhmiPasswd, AsksOnTheTerminalWhenThereIsNoStdin) {
    std::string out;
    std::string err;
    ASSERT_EQ(run({"--user", "bob", "--iterations", "100000"}, "", &out, &err), 0) << err;
    Credentials c;
    ASSERT_TRUE(Credentials::parse(out, &c, nullptr));
    EXPECT_EQ(c.find("bob")->role, Role::kViewer) << "a viewer unless said";
    EXPECT_TRUE(verify_password("typed at the terminal", c.find("bob")->hash));
}

TEST(WebhmiPasswd, CalibratesTheIterationsToTheMachine) {
    std::string out;
    std::string err;
    // 100 000 iterations take 1 s here (10 us each), so 1500 ms is 150 000.
    ASSERT_EQ(run({"--user", "ana", "--calibrate", "1500", "--stdin"}, "a long enough password\n",
                  &out, &err),
              0)
        << err;
    EXPECT_NE(out.find("$150000$"), std::string::npos) << out;
    EXPECT_NE(err.find("150000 iterations"), std::string::npos) << err;
    // A target the machine cannot reach does not go below the floor.
    ASSERT_EQ(run({"--user", "ana", "--calibrate", "1", "--stdin"}, "a long enough password\n",
                  &out, &err),
              0)
        << err;
    EXPECT_NE(out.find("$100000$"), std::string::npos) << out;
}

TEST(WebhmiPasswd, RefusesWhatIsWrongWithoutWritingALine) {
    std::string out;
    std::string err;
    const auto rc = [&](std::vector<std::string> args, const std::string& input) {
        return run(args, input, &out, &err);
    };
    EXPECT_EQ(rc({"--stdin"}, "a long enough password\n"), 2) << "no user";
    EXPECT_EQ(rc({"--user", "Ana", "--stdin"}, "a long enough password\n"), 2);
    EXPECT_EQ(rc({"--user", "ana", "--role", "root"}, ""), 2);
    EXPECT_EQ(rc({"--user", "ana", "--iterations", "99999", "--stdin"}, "a long enough password\n"),
              2);
    EXPECT_EQ(rc({"--user", "ana", "--iterations", "x"}, ""), 2);
    EXPECT_EQ(rc({"--user", "ana", "--iterations", "100000", "--calibrate", "10"}, ""), 2);
    EXPECT_EQ(rc({"--user", "ana", "--bogus"}, ""), 2);
    EXPECT_EQ(rc({"--user", "ana", "--stdin"}, "short\n"), 1) << "a short password";
    EXPECT_EQ(rc({"--user", "ana", "--stdin"}, ""), 1) << "nothing on stdin";
    EXPECT_EQ(rc({"--user", "ana", "--stdin"}, std::string(300, 'x') + "\n"), 1);
    EXPECT_EQ(out, "") << "no line was written by the last";
    EXPECT_EQ(rc({"--help"}, ""), 0);
    EXPECT_NE(out.find("usage"), std::string::npos);
}

}  // namespace
}  // namespace security
}  // namespace webhmi
