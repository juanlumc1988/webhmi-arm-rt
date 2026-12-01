// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// StaticSite::load_directory() against real directories, above all the ones that
// are not what they should be: links that leave the web root, files it must not
// serve, limits, and a root that is wrong.

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "temp_tree.h"
#include "webhmi/http/static_site.h"
#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::header_of;
using webhmi::testing_support::TempTree;

namespace {

constexpr const char* kSecret = "TOP-SECRET-DO-NOT-SERVE";

std::string fake_gzip(std::size_t size = 8) {
    std::string out = "\x1f\x8b";
    out.resize(size, 'z');
    return out;
}

Request get(const std::string& path, const std::string& accept_encoding = "") {
    Request r;
    r.path = path;
    if (!accept_encoding.empty()) {
        r.headers.emplace_back("Accept-Encoding", accept_encoding);
    }
    return r;
}

bool mentions(const std::vector<std::string>& lines, const std::string& text) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) {
        return line.find(text) != std::string::npos;
    });
}

class StaticLoader : public ::testing::Test {
protected:
    bool load(const StaticLimits& limits = StaticLimits()) {
        error_.clear();
        return site_.load_directory(tree_.site().string(), limits, &report_, &error_);
    }

    TempTree tree_;
    StaticSite site_;
    LoadReport report_;
    std::string error_;
};

}  // namespace

TEST_F(StaticLoader, ServesEveryFileOfTheTreeAtItsPath) {
    tree_.write_site("index.html", "<html>home</html>");
    tree_.write_site("css/site.css", "body{}");
    tree_.write_site("js/deep/app.js", "console.log(1)");
    ASSERT_TRUE(load()) << error_;

    EXPECT_EQ(report_.files, 3U);
    EXPECT_EQ(report_.bytes, std::string("<html>home</html>").size() + 6U + 14U);
    EXPECT_TRUE(report_.skipped.empty());
    EXPECT_EQ(site_.serve(get("/")).body, "<html>home</html>");
    EXPECT_EQ(site_.serve(get("/css/site.css")).body, "body{}");
    EXPECT_EQ(header_of(site_.serve(get("/js/deep/app.js")), "Content-Type"),
              "text/javascript; charset=utf-8");
    EXPECT_EQ(site_.serve(get("/js")).status, 404);
}

TEST_F(StaticLoader, AFileBesideItsGzFormIsServedWithBoth) {
    tree_.write_site("index.html", "<html>home</html>");
    tree_.write_site("app.js", std::string(500, 'a'));
    tree_.write_site("app.js.gz", fake_gzip());
    ASSERT_TRUE(load()) << error_;

    EXPECT_EQ(report_.files, 2U) << "the file and its gzip form count once";
    EXPECT_EQ(report_.bytes, 17U + 500U + 8U);
    const Response zipped = site_.serve(get("/app.js", "gzip"));
    EXPECT_EQ(zipped.body, fake_gzip());
    EXPECT_EQ(header_of(zipped, "Content-Encoding"), "gzip");
    EXPECT_EQ(site_.serve(get("/app.js")).body, std::string(500, 'a'));
    EXPECT_EQ(site_.serve(get("/app.js.gz")).status, 404) << "a gzip form is not a file of its own";
}

TEST_F(StaticLoader, AGzFileWithNothingBesideItIsAFileOfItsOwn) {
    tree_.write_site("index.html", "x");
    tree_.write_site("data.tar.gz", "whatever bytes");
    ASSERT_TRUE(load()) << error_;
    const Response r = site_.serve(get("/data.tar.gz", "gzip"));
    EXPECT_EQ(r.body, "whatever bytes");
    EXPECT_EQ(header_of(r, "Content-Type"), "application/gzip");
    EXPECT_EQ(header_of(r, "Content-Encoding"), "<absent>");
}

TEST_F(StaticLoader, AGzFormThatIsNotGzipDataFailsTheLoadAndLeavesTheSiteAsItWas) {
    ASSERT_TRUE(site_.add("/before.txt", "kept", "", nullptr));
    tree_.write_site("index.html", "x");
    tree_.write_site("app.js", std::string(500, 'a'));
    tree_.write_site("app.js.gz", "this is not gzip");
    EXPECT_FALSE(load());
    EXPECT_NE(error_.find("app.js"), std::string::npos) << error_;
    EXPECT_EQ(site_.file_count(), 1U);
    EXPECT_EQ(site_.serve(get("/index.html")).status, 404) << "nothing of the tree is there";
    EXPECT_EQ(site_.serve(get("/before.txt")).body, "kept");
}

TEST_F(StaticLoader, HiddenFilesAndDirectoriesAreNotServed) {
    tree_.write_site("index.html", "x");
    tree_.write_site(".env", kSecret);
    tree_.write_site(".git/config", kSecret);
    tree_.write_site("sub/.htpasswd", kSecret);
    tree_.write_site(".well-known/security.txt", kSecret);
    ASSERT_TRUE(load()) << error_;

    EXPECT_EQ(report_.files, 1U);
    for (const char* p : {"/.env", "/.git/config", "/sub/.htpasswd", "/.well-known/security.txt"}) {
        const Response r = site_.serve(get(p));
        EXPECT_EQ(r.status, 404) << p;
        EXPECT_EQ(r.body.find(kSecret), std::string::npos);
    }
    EXPECT_TRUE(mentions(report_.skipped, "/.env"));
    EXPECT_TRUE(mentions(report_.skipped, "/.git"));
    EXPECT_FALSE(mentions(report_.skipped, "/.git/config")) << "a hidden directory is not entered";
}

TEST_F(StaticLoader, ALinkToAFileInsideTheRootIsServedUnderTheLinksName) {
    tree_.write_site("index.html", "x");
    tree_.write_site("releases/1.2/app.js", "release code");
    tree_.link_in_site("app.js", "releases/1.2/app.js");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(site_.serve(get("/app.js")).body, "release code");
    EXPECT_EQ(site_.serve(get("/releases/1.2/app.js")).body, "release code");
    EXPECT_EQ(report_.files, 3U);
}

TEST_F(StaticLoader, ALinkThatLeavesTheRootIsLeftOut) {
    TempTree::write(tree_.outside(), "secret.txt", kSecret);
    tree_.write_site("index.html", "x");
    tree_.link_in_site("secret.txt", tree_.outside() / "secret.txt");  // absolute
    tree_.link_in_site("rel/secret.txt", "../../outside/secret.txt");  // relative
    tree_.link_in_site("etc-passwd", "/etc/passwd");
    ASSERT_TRUE(load()) << error_;

    EXPECT_EQ(report_.files, 1U);
    for (const char* p : {"/secret.txt", "/rel/secret.txt", "/etc-passwd"}) {
        const Response r = site_.serve(get(p));
        EXPECT_EQ(r.status, 404) << p;
        EXPECT_EQ(r.body.find(kSecret), std::string::npos) << p;
        EXPECT_EQ(r.body.find("root:"), std::string::npos) << p;
    }
    EXPECT_TRUE(mentions(report_.skipped, "leaves the root")) << "and the report says so";
}

TEST_F(StaticLoader, ALinkThatCleverlyComesBackToTheRootIsHonouredAndOnlyThen) {
    tree_.write_site("index.html", "x");
    tree_.write_site("real.txt", "inside");
    // Goes out of the root and back in: it resolves to a file inside.
    tree_.link_in_site("back.txt", "../site/real.txt");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(site_.serve(get("/back.txt")).body, "inside");
}

TEST_F(StaticLoader, ALinkToADirectoryIsNotFollowedWhereverItPoints) {
    TempTree::write(tree_.outside(), "secret.txt", kSecret);
    tree_.write_site("index.html", "x");
    tree_.write_site("real/file.txt", "inside");
    tree_.link_in_site("docs", tree_.outside());  // out of the root
    tree_.link_in_site("alias", "real");          // within it
    tree_.link_in_site("loop", ".");              // to itself
    tree_.link_in_site("real/up", "..");          // to its parent
    ASSERT_TRUE(load()) << error_ << " (and it must not hang on the loops)";

    EXPECT_EQ(report_.files, 2U);
    for (const char* p :
         {"/docs/secret.txt", "/alias/file.txt", "/loop/index.html", "/real/up/index.html"}) {
        EXPECT_EQ(site_.serve(get(p)).status, 404) << p;
    }
    EXPECT_EQ(site_.serve(get("/real/file.txt")).body, "inside");
}

TEST_F(StaticLoader, ABrokenOrLoopingLinkIsLeftOutNotAnError) {
    tree_.write_site("index.html", "x");
    tree_.link_in_site("dangling", "does-not-exist");
    tree_.link_in_site("a", "b");
    tree_.link_in_site("b", "a");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(report_.files, 1U);
    EXPECT_TRUE(mentions(report_.skipped, "/dangling"));
    EXPECT_TRUE(mentions(report_.skipped, "/a"));
}

TEST_F(StaticLoader, AFifoIsLeftOutAndDoesNotBlockTheLoad) {
    tree_.write_site("index.html", "x");
    ASSERT_EQ(::mkfifo((tree_.site() / "pipe").c_str(), 0600), 0);
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(report_.files, 1U);
    EXPECT_TRUE(mentions(report_.skipped, "not a regular file"));
}

TEST_F(StaticLoader, NamesWithSpacesAccentsAndPercentSignsAreRequestedEncoded) {
    tree_.write_site("index.html", "x");
    tree_.write_site("a b.txt", "space");
    tree_.write_site("\xC3\xB1.txt", "enye");
    tree_.write_site("50%.txt", "percent");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(site_.serve(get("/a%20b.txt")).body, "space");
    EXPECT_EQ(site_.serve(get("/%C3%B1.txt")).body, "enye");
    EXPECT_EQ(site_.serve(get("/50%25.txt")).body, "percent");
}

TEST_F(StaticLoader, ANameThatCannotBeRequestedIsLeftOutWithAReason) {
    tree_.write_site("index.html", "x");
    tree_.write_site("tab\there.txt", "control character");
    tree_.write_site("back\\slash.txt", "backslash");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(report_.files, 1U);
    EXPECT_TRUE(mentions(report_.skipped, "cannot be requested"));
}

TEST_F(StaticLoader, EmptyAndLargeishFilesAreServedIntact) {
    tree_.write_site("index.html", "x");
    tree_.write_site("empty.txt", "");
    std::string big(std::size_t{1024} * 1024, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<char>(i * 31U);
    }
    tree_.write_site("big.bin", big);
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(site_.serve(get("/empty.txt")).status, 200);
    EXPECT_EQ(site_.serve(get("/big.bin")).body, big);
}

// ---- limits and failures: loud, and all or nothing -------------------------------------

TEST_F(StaticLoader, AFileOverTheLimitFailsTheLoadNamingIt) {
    tree_.write_site("index.html", "x");
    tree_.write_site("assets/huge.bin", std::string(2000, 'x'));
    StaticLimits limits;
    limits.max_file_bytes = 1999;
    EXPECT_FALSE(load(limits));
    EXPECT_NE(error_.find("/assets/huge.bin"), std::string::npos) << error_;
    EXPECT_NE(error_.find("2000"), std::string::npos) << error_;
    EXPECT_EQ(site_.file_count(), 0U);

    limits.max_file_bytes = 2000;
    EXPECT_TRUE(load(limits)) << "exactly at the limit is within it: " << error_;
}

TEST_F(StaticLoader, TooManyFilesOrTooManyBytesFailTheLoad) {
    for (int i = 0; i < 5; ++i) {
        tree_.write_site("f" + std::to_string(i) + ".txt", std::string(100, 'x'));
    }
    StaticLimits few;
    few.max_files = 4;
    EXPECT_FALSE(load(few));
    EXPECT_NE(error_.find("more than 4 files"), std::string::npos) << error_;

    StaticLimits small;
    small.max_total_bytes = 499;
    EXPECT_FALSE(load(small));
    EXPECT_NE(error_.find("together"), std::string::npos) << error_;
    EXPECT_EQ(site_.file_count(), 0U);

    few.max_files         = 5;
    small.max_total_bytes = 500;
    StaticLimits both;
    both.max_files       = 5;
    both.max_total_bytes = 500;
    EXPECT_TRUE(load(both)) << "at the limits is within them: " << error_;
}

TEST_F(StaticLoader, ABadRootIsAnErrorThatSaysSo) {
    std::string error;
    LoadReport report;
    EXPECT_FALSE(
        site_.load_directory((tree_.site() / "nowhere").string(), StaticLimits(), &report, &error));
    EXPECT_NE(error.find("nowhere"), std::string::npos) << error;

    tree_.write_site("a-file.txt", "x");
    EXPECT_FALSE(site_.load_directory((tree_.site() / "a-file.txt").string(), StaticLimits(),
                                      &report, &error));
    EXPECT_NE(error.find("not a directory"), std::string::npos) << error;

    EXPECT_FALSE(site_.load_directory("", StaticLimits(), &report, &error));
}

TEST_F(StaticLoader, NothingToServeIsAnErrorBecauseItIsAMisconfiguration) {
    EXPECT_FALSE(load()) << "an empty directory";
    EXPECT_NE(error_.find("nothing to serve"), std::string::npos) << error_;

    tree_.write_site(".hidden", "x");
    EXPECT_FALSE(load()) << "only hidden files";
}

TEST_F(StaticLoader, TheRootMayBeGivenWithATrailingSlashOrAsALink) {
    tree_.write_site("index.html", "home");
    std::string error;
    LoadReport report;

    StaticSite with_slash;
    ASSERT_TRUE(
        with_slash.load_directory(tree_.site().string() + "/", StaticLimits(), &report, &error))
        << error;
    EXPECT_EQ(with_slash.serve(get("/")).body, "home");

    const std::filesystem::path link = tree_.outside() / "current";
    std::filesystem::create_directory_symlink(tree_.site(), link);
    StaticSite through_link;
    ASSERT_TRUE(through_link.load_directory(link.string(), StaticLimits(), &report, &error))
        << error;
    EXPECT_EQ(through_link.serve(get("/")).body, "home");
}

TEST_F(StaticLoader, ALoadAddsToWhatIsThereAndRefusesAPathThatIsAlreadyThere) {
    ASSERT_TRUE(site_.add("/config.js", "generated", "", nullptr));
    tree_.write_site("index.html", "x");
    ASSERT_TRUE(load()) << error_;
    EXPECT_EQ(site_.file_count(), 2U);
    EXPECT_EQ(report_.files, 1U) << "the report counts what this load added";

    StaticSite other;
    ASSERT_TRUE(other.add("/index.html", "mine", "", nullptr));
    std::string error;
    EXPECT_FALSE(other.load_directory(tree_.site().string(), StaticLimits(), &report_, &error));
    EXPECT_NE(error.find("/index.html"), std::string::npos) << error;
    EXPECT_EQ(other.serve(get("/index.html")).body, "mine");
}

// ---- the property that matters: nothing outside is reachable, whatever is asked -----------

TEST_F(StaticLoader, NoRequestReachesAFileOutsideTheRoot) {
    TempTree::write(tree_.outside(), "secret.txt", kSecret);
    tree_.write_site("index.html", "home");
    tree_.link_in_site("leak.txt", tree_.outside() / "secret.txt");
    tree_.link_in_site("leakdir", tree_.outside());
    ASSERT_TRUE(load()) << error_;

    const std::vector<std::string> attempts = {
        "/../outside/secret.txt",
        "/%2e%2e/outside/secret.txt",
        "/..%2foutside%2fsecret.txt",
        "/%2e%2e%2foutside%2fsecret.txt",
        "/leak.txt",
        "/leakdir/secret.txt",
        "/leakdir/../secret.txt",
        "/./../outside/secret.txt",
        "//outside/secret.txt",
        "/index.html/../../outside/secret.txt",
        "/..\\outside\\secret.txt",
        "/%2e%2e%5coutside%5csecret.txt",
        "/" + tree_.outside().string() + "/secret.txt",
        "/%2e%2e/%2e%2e/%2e%2e/%2e%2e/etc/passwd",
    };
    for (const std::string& path : attempts) {
        const Response r = site_.serve(get(path));
        EXPECT_NE(r.status, 200) << path;
        EXPECT_EQ(r.body.find(kSecret), std::string::npos) << path;
        EXPECT_EQ(r.body.find("root:"), std::string::npos) << path;
    }
}
