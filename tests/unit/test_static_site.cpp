// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/static_site.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "http_test_util.h"
#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)
using webhmi::testing_support::header_of;

namespace {

// Something that begins like gzip data and is smaller than `original_size`.
std::string fake_gzip(std::size_t size = 8) {
    std::string out = "\x1f\x8b";
    out.resize(size, 'z');
    return out;
}

Request request(const std::string& path, Method method = Method::kGet) {
    Request r;
    r.method = method;
    r.path   = path;
    return r;
}

Request request_with(const std::string& path, const std::string& header, const std::string& value,
                     Method method = Method::kGet) {
    Request r = request(path, method);
    r.headers.emplace_back(header, value);
    return r;
}

class StaticSiteTest : public ::testing::Test {
protected:
    void SetUp() override {
        std::string error;
        ASSERT_TRUE(site_.add("/index.html", "<html>home</html>", "", &error)) << error;
        ASSERT_TRUE(site_.add("/app.js", std::string(400, 'a'), fake_gzip(), &error)) << error;
        ASSERT_TRUE(site_.add("/css/site.css", "body{}", "", &error)) << error;
        ASSERT_TRUE(site_.add("/sub/index.html", "<html>sub</html>", "", &error)) << error;
    }
    StaticSite site_;
};

}  // namespace

// ---- what is a servable path -------------------------------------------------

TEST(StaticSitePath, AcceptsOrdinaryFilePaths) {
    for (const char* p : {"/a", "/index.html", "/css/app.css", "/a b.txt", "/50%.txt",
                          "/.well-known/x", "/a/b/c/d.e.f", "/\xC3\xB1.txt"}) {
        EXPECT_TRUE(StaticSite::valid_path(p)) << p;
    }
}

TEST(StaticSitePath, RefusesWhatCannotBeAFilePath) {
    const std::string nul("/a\0b", 4);
    for (const std::string& p :
         {std::string(""), std::string("/"), std::string("a"), std::string("a/b"),
          std::string("/a/"), std::string("//a"), std::string("/a//b"), std::string("/./a"),
          std::string("/a/./b"), std::string("/../a"), std::string("/a/../b"), std::string("/a/.."),
          std::string("/a\\b"), std::string("/a\nb"), std::string("/a\x7f"), nul}) {
        EXPECT_FALSE(StaticSite::valid_path(p)) << "'" << p << "'";
    }
}

TEST(StaticSiteAdd, RefusesBadPathsDuplicatesAndBadGzipAndAddsNothingThen) {
    StaticSite site;
    std::string error;
    EXPECT_TRUE(site.add("/a.txt", "x", "", &error));
    EXPECT_FALSE(site.add("/a.txt", "again", "", &error));
    EXPECT_NE(error.find("already"), std::string::npos) << error;
    EXPECT_FALSE(site.add("/../b", "x", "", &error));
    EXPECT_FALSE(site.add("/b.txt", "xxxxxxxxxx", "not gzip at all", &error));
    EXPECT_NE(error.find("gzip"), std::string::npos) << error;
    EXPECT_EQ(site.file_count(), 1U);
    EXPECT_EQ(site.serve(request("/b.txt")).status, 404) << "a refused file is not half there";
}

TEST(StaticSiteAdd, AGzipFormThatIsNotSmallerIsNotKept) {
    StaticSite site;
    ASSERT_TRUE(site.add("/same.txt", std::string(8, 'a'), fake_gzip(8), nullptr));
    ASSERT_TRUE(site.add("/bigger.txt", "abc", fake_gzip(20), nullptr));
    for (const char* p : {"/same.txt", "/bigger.txt"}) {
        const Response r = site.serve(request_with(p, "Accept-Encoding", "gzip"));
        EXPECT_EQ(r.status, 200);
        EXPECT_EQ(header_of(r, "Content-Encoding"), "<absent>") << p;
        EXPECT_EQ(header_of(r, "Vary"), "<absent>") << p << ": there is only one form";
    }
}

TEST(StaticSiteAdd, CountsTheBytesItHolds) {
    StaticSite site;
    ASSERT_TRUE(site.add("/a", std::string(100, 'a'), fake_gzip(10), nullptr));
    ASSERT_TRUE(site.add("/b", std::string(50, 'b'), "", nullptr));
    EXPECT_EQ(site.file_count(), 2U);
    EXPECT_EQ(site.byte_count(), 100U + 10U + 50U);
}

// ---- types --------------------------------------------------------------------

TEST(StaticSiteTypes, ComeFromTheExtensionWithoutRegardToCase) {
    struct Case {
        const char* path;
        const char* type;
    };
    const Case cases[] = {
        {"/a.html", "text/html; charset=utf-8"},
        {"/a.HTM", "text/html; charset=utf-8"},
        {"/a.css", "text/css; charset=utf-8"},
        {"/a.js", "text/javascript; charset=utf-8"},
        {"/a.mjs", "text/javascript; charset=utf-8"},
        {"/a.json", "application/json; charset=utf-8"},
        {"/a.js.map", "application/json; charset=utf-8"},
        {"/a.webmanifest", "application/manifest+json; charset=utf-8"},
        {"/a.txt", "text/plain; charset=utf-8"},
        {"/a.svg", "image/svg+xml"},
        {"/a.PNG", "image/png"},
        {"/a.jpg", "image/jpeg"},
        {"/a.jpeg", "image/jpeg"},
        {"/a.gif", "image/gif"},
        {"/a.webp", "image/webp"},
        {"/a.ico", "image/x-icon"},
        {"/a.woff", "font/woff"},
        {"/a.woff2", "font/woff2"},
        {"/a.ttf", "font/ttf"},
        {"/a.wasm", "application/wasm"},
        {"/a.gz", "application/gzip"},
        {"/a.unknown", "application/octet-stream"},
        {"/noextension", "application/octet-stream"},
        {"/trailingdot.", "application/octet-stream"},
        {"/.hidden", "application/octet-stream"},
        {"/dir.html/file", "application/octet-stream"},
    };
    for (const Case& c : cases) {
        StaticSite site;
        ASSERT_TRUE(site.add(c.path, "x", "", nullptr)) << c.path;
        EXPECT_EQ(header_of(site.serve(request(c.path)), "Content-Type"), c.type) << c.path;
    }
}

// ---- GET and HEAD ---------------------------------------------------------------

TEST_F(StaticSiteTest, ServesAFileWithItsTypeAndValidators) {
    const Response r = site_.serve(request("/css/site.css"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "body{}");
    EXPECT_EQ(header_of(r, "Content-Type"), "text/css; charset=utf-8");
    EXPECT_EQ(header_of(r, "Cache-Control"), "no-cache");
    EXPECT_EQ(header_of(r, "X-Content-Type-Options"), "nosniff");
    const std::string etag = header_of(r, "ETag");
    ASSERT_GE(etag.size(), 3U);
    EXPECT_EQ(etag.front(), '"') << "a strong validator: no W/ prefix";
    EXPECT_EQ(etag.back(), '"');
}

TEST_F(StaticSiteTest, HeadSendsTheHeadersAndTheLengthButNoBody) {
    const Response get  = site_.serve(request("/css/site.css"));
    const Response head = site_.serve(request("/css/site.css", Method::kHead));
    EXPECT_EQ(head.status, 200);
    EXPECT_TRUE(head.body.empty());
    EXPECT_EQ(header_of(head, "Content-Length"), "6");
    EXPECT_EQ(header_of(head, "ETag"), header_of(get, "ETag"));
    EXPECT_EQ(header_of(head, "Content-Type"), header_of(get, "Content-Type"));
}

TEST_F(StaticSiteTest, ABinaryFileSurvivesIntact) {
    std::string bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<char>(i));
    }
    ASSERT_TRUE(site_.add("/data.bin", bytes, "", nullptr));
    EXPECT_EQ(site_.serve(request("/data.bin")).body, bytes) << "NUL and high bytes included";
}

TEST_F(StaticSiteTest, AnEmptyFileIsServed) {
    ASSERT_TRUE(site_.add("/empty.txt", "", "", nullptr));
    const Response r = site_.serve(request("/empty.txt"));
    EXPECT_EQ(r.status, 200);
    EXPECT_TRUE(r.body.empty());
}

TEST_F(StaticSiteTest, ThePathIsPercentDecodedBeforeTheLookup) {
    ASSERT_TRUE(site_.add("/a b.txt", "space", "", nullptr));
    ASSERT_TRUE(site_.add("/50%.txt", "percent", "", nullptr));
    ASSERT_TRUE(site_.add("/\xC3\xB1.txt", "enye", "", nullptr));
    EXPECT_EQ(site_.serve(request("/a%20b.txt")).body, "space");
    EXPECT_EQ(site_.serve(request("/50%25.txt")).body, "percent");
    EXPECT_EQ(site_.serve(request("/%C3%B1.txt")).body, "enye");
    EXPECT_EQ(site_.serve(request("/%61pp.js")).status, 200) << "an encoded letter is the letter";
}

TEST_F(StaticSiteTest, ThePathIsCaseSensitive) {
    EXPECT_EQ(site_.serve(request("/App.js")).status, 404);
    EXPECT_EQ(site_.serve(request("/INDEX.HTML")).status, 404);
}

// ---- index ---------------------------------------------------------------------

TEST_F(StaticSiteTest, APathEndingInASlashAsksForItsIndex) {
    EXPECT_EQ(site_.serve(request("/")).body, "<html>home</html>");
    EXPECT_EQ(site_.serve(request("/sub/")).body, "<html>sub</html>");
    EXPECT_EQ(site_.serve(request("/index.html")).body, "<html>home</html>");
}

TEST_F(StaticSiteTest, ADirectoryWithoutTheSlashOrWithoutAnIndexIsNotFound) {
    ASSERT_TRUE(site_.add("/noindex/file.txt", "x", "", nullptr));
    EXPECT_EQ(site_.serve(request("/sub")).status, 404) << "no redirect: the path is not a file";
    EXPECT_EQ(site_.serve(request("/noindex/")).status, 404);
    EXPECT_EQ(site_.serve(request("/css/")).status, 404);
    EXPECT_EQ(site_.serve(request("/index.html/")).status, 404);
}

TEST(StaticSiteIndex, TheIndexNameIsConfigurable) {
    StaticOptions options;
    options.index = "home.htm";
    StaticSite site(options);
    ASSERT_TRUE(site.add("/home.htm", "h", "", nullptr));
    ASSERT_TRUE(site.add("/index.html", "i", "", nullptr));
    EXPECT_EQ(site.serve(request("/")).body, "h");
}

// ---- not a file ------------------------------------------------------------------

TEST_F(StaticSiteTest, AnUnknownPathIsTheRoutersNotFound) {
    const Router router;
    const Response expected = router.dispatch(request("/nothing"));
    const Response r        = site_.serve(request("/nothing"));
    EXPECT_EQ(r.status, 404);
    EXPECT_EQ(r.body, expected.body) << "one 404 for the whole server";
    EXPECT_EQ(header_of(r, "Content-Type"), "application/json");
}

TEST_F(StaticSiteTest, OtherMethodsOnAFileAre405AndOnNothingAre404) {
    for (const Method m :
         {Method::kPost, Method::kPut, Method::kPatch, Method::kDelete, Method::kOptions}) {
        const Response r = site_.serve(request("/app.js", m));
        EXPECT_EQ(r.status, 405) << to_string(m);
        EXPECT_EQ(header_of(r, "Allow"), "GET, HEAD");
        EXPECT_EQ(site_.serve(request("/nothing", m)).status, 404) << to_string(m);
    }
}

TEST_F(StaticSiteTest, ABadlyEncodedPathIs400) {
    for (const char* p : {"/a%zz", "/a%", "/%1", "/%00", "/index.html%00.png", "", "no-slash"}) {
        EXPECT_EQ(site_.serve(request(p)).status, 400) << "'" << p << "'";
    }
}

// The one rule that matters most: no request reaches anything that was not loaded.
TEST_F(StaticSiteTest, NoPathEscapesTheTable) {
    for (const char* p : {"/../etc/passwd",
                          "/..",
                          "/../",
                          "/%2e%2e/etc/passwd",
                          "/%2E%2E%2Fetc%2Fpasswd",
                          "/css/../index.html",
                          "/css/%2e%2e/index.html",
                          "/./index.html",
                          "/css/./site.css",
                          "//index.html",
                          "/css//site.css",
                          "/css\\site.css",
                          "/css%5Csite.css",
                          "/..%2f..%2fetc%2fpasswd",
                          "/%2e%2e%5c%2e%2e%5cwindows",
                          "/index.html%2f",
                          "/index.html/.",
                          "/index.html/..",
                          "/.%2e/index.html",
                          "/css/site.css/../../index.html"}) {
        const Response r = site_.serve(request(p));
        EXPECT_TRUE(r.status == 404 || r.status == 400) << p << " -> " << r.status;
        EXPECT_EQ(r.body.find("home"), std::string::npos) << p << " must not reach a file";
    }
}

// ---- conditional requests ---------------------------------------------------------

TEST_F(StaticSiteTest, TheETagIsStableAndFollowsTheContent) {
    const std::string first = header_of(site_.serve(request("/css/site.css")), "ETag");
    EXPECT_EQ(header_of(site_.serve(request("/css/site.css")), "ETag"), first);

    StaticSite other;
    ASSERT_TRUE(other.add("/css/site.css", "body{}", "", nullptr));
    EXPECT_EQ(header_of(other.serve(request("/css/site.css")), "ETag"), first)
        << "the same bytes, the same tag, on another board";

    StaticSite changed;
    ASSERT_TRUE(changed.add("/css/site.css", "body{color:red}", "", nullptr));
    EXPECT_NE(header_of(changed.serve(request("/css/site.css")), "ETag"), first);

    StaticSite flipped;
    ASSERT_TRUE(flipped.add("/css/site.css", "body}{", "", nullptr));
    EXPECT_NE(header_of(flipped.serve(request("/css/site.css")), "ETag"), first)
        << "the same bytes in another order";
}

TEST_F(StaticSiteTest, IfNoneMatchWithTheCurrentETagIs304WithoutBody) {
    const Response fresh   = site_.serve(request("/css/site.css"));
    const std::string etag = header_of(fresh, "ETag");

    const Response r = site_.serve(request_with("/css/site.css", "If-None-Match", etag));
    EXPECT_EQ(r.status, 304);
    EXPECT_TRUE(r.body.empty());
    EXPECT_EQ(header_of(r, "ETag"), etag) << "a 304 repeats the validator";
    EXPECT_EQ(header_of(r, "Cache-Control"), "no-cache");
    EXPECT_EQ(header_of(r, "Content-Type"), "<absent>");
}

TEST_F(StaticSiteTest, IfNoneMatchIsAListAndMayBeWeakOrAStar) {
    const std::string etag = header_of(site_.serve(request("/css/site.css")), "ETag");
    for (const std::string& header :
         {etag, "W/" + etag, R"("other", )" + etag, etag + R"( , "other")", R"("a","b",)" + etag,
          "  " + etag + "  ", std::string("*")}) {
        EXPECT_EQ(site_.serve(request_with("/css/site.css", "If-None-Match", header)).status, 304)
            << header;
    }
}

TEST_F(StaticSiteTest, AnETagThatIsNotTheCurrentOneGetsTheFile) {
    const std::string etag = header_of(site_.serve(request("/css/site.css")), "ETag");
    for (const std::string& header :
         {std::string("\"stale\""), std::string("W/\"stale\""), std::string(""), std::string("\""),
          std::string("garbage"), std::string("\"unterminated"), std::string(","),
          etag.substr(0, etag.size() - 1), etag + "x", std::string("W/")}) {
        const Response r = site_.serve(request_with("/css/site.css", "If-None-Match", header));
        EXPECT_EQ(r.status, 200) << "'" << header << "'";
        EXPECT_EQ(r.body, "body{}");
    }
}

TEST_F(StaticSiteTest, ANotModifiedHeadIsAlso304) {
    const std::string etag = header_of(site_.serve(request("/css/site.css")), "ETag");
    const Response r =
        site_.serve(request_with("/css/site.css", "If-None-Match", etag, Method::kHead));
    EXPECT_EQ(r.status, 304);
    EXPECT_TRUE(r.body.empty());
}

TEST_F(StaticSiteTest, TheETagOfOneFileDoesNotValidateAnother) {
    const std::string css = header_of(site_.serve(request("/css/site.css")), "ETag");
    EXPECT_EQ(site_.serve(request_with("/index.html", "If-None-Match", css)).status, 200);
}

// ---- gzip ---------------------------------------------------------------------------

TEST_F(StaticSiteTest, AClientThatAcceptsGzipGetsTheGzipForm) {
    const Response r = site_.serve(request_with("/app.js", "Accept-Encoding", "gzip, deflate, br"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, fake_gzip());
    EXPECT_EQ(header_of(r, "Content-Encoding"), "gzip");
    EXPECT_EQ(header_of(r, "Vary"), "Accept-Encoding");
    EXPECT_EQ(header_of(r, "Content-Type"), "text/javascript; charset=utf-8")
        << "the type of the file, not of its encoding";
}

TEST_F(StaticSiteTest, AClientThatDoesNotGetsTheFileItselfAndTheCacheIsToldItVaries) {
    for (const char* header :
         {"", "identity", "deflate", "br", "gzip;q=0", "gzip; q=0.0", "gzip;q=0.000", "*;q=0",
          "x-gzip", "gzip;q=banana", "gzip;level=9", "gzip;q=2", "gzip;q=-1"}) {
        const Response r = site_.serve(request_with("/app.js", "Accept-Encoding", header));
        EXPECT_EQ(r.body, std::string(400, 'a')) << "'" << header << "'";
        EXPECT_EQ(header_of(r, "Content-Encoding"), "<absent>") << header;
        EXPECT_EQ(header_of(r, "Vary"), "Accept-Encoding") << header;
    }
    const Response none = site_.serve(request("/app.js"));
    EXPECT_EQ(none.body, std::string(400, 'a')) << "no header at all";
    EXPECT_EQ(header_of(none, "Vary"), "Accept-Encoding");
}

TEST_F(StaticSiteTest, GzipIsAcceptedInAllTheWaysTheStandardAllows) {
    for (const char* header :
         {"gzip", "GZIP", "Gzip", " gzip ", "deflate, gzip", "gzip;q=1", "gzip;q=0.5",
          "gzip ; q=0.001", "gzip;Q=0.5", "*", "br, *", "*;q=0.1", "identity;q=1, gzip;q=0.5",
          "gzip;q=0, gzip", "*;q=0, gzip"}) {
        const Response r = site_.serve(request_with("/app.js", "Accept-Encoding", header));
        EXPECT_EQ(header_of(r, "Content-Encoding"), "gzip") << "'" << header << "'";
    }
}

TEST_F(StaticSiteTest, AnExplicitRefusalOfGzipBeatsAWildcard) {
    for (const char* header : {"*, gzip;q=0", "gzip;q=0, *", "gzip;q=0, *;q=1"}) {
        const Response r = site_.serve(request_with("/app.js", "Accept-Encoding", header));
        EXPECT_EQ(header_of(r, "Content-Encoding"), "<absent>") << header;
    }
}

TEST_F(StaticSiteTest, EachFormHasItsOwnETagAndIsValidatedOnlyByIt) {
    const Response plain         = site_.serve(request("/app.js"));
    const Response zipped        = site_.serve(request_with("/app.js", "Accept-Encoding", "gzip"));
    const std::string plain_tag  = header_of(plain, "ETag");
    const std::string zipped_tag = header_of(zipped, "ETag");
    EXPECT_NE(plain_tag, zipped_tag) << "different bytes are different representations";

    EXPECT_EQ(site_.serve(request_with("/app.js", "If-None-Match", plain_tag)).status, 304);
    {
        Request r = request_with("/app.js", "If-None-Match", zipped_tag);
        r.headers.emplace_back("Accept-Encoding", "gzip");
        const Response answer = site_.serve(r);
        EXPECT_EQ(answer.status, 304);
        EXPECT_EQ(header_of(answer, "Vary"), "Accept-Encoding");
        EXPECT_EQ(header_of(answer, "ETag"), zipped_tag);
    }
    // The tag of the plain form does not validate the gzip form, nor the reverse.
    Request mixed = request_with("/app.js", "If-None-Match", plain_tag);
    mixed.headers.emplace_back("Accept-Encoding", "gzip");
    EXPECT_EQ(site_.serve(mixed).status, 200);
    EXPECT_EQ(site_.serve(request_with("/app.js", "If-None-Match", zipped_tag)).status, 200);
}

TEST_F(StaticSiteTest, HeadOfTheGzipFormGivesTheLengthOfTheGzipForm) {
    const Request r     = request_with("/app.js", "Accept-Encoding", "gzip", Method::kHead);
    const Response head = site_.serve(r);
    EXPECT_EQ(head.status, 200);
    EXPECT_TRUE(head.body.empty());
    EXPECT_EQ(header_of(head, "Content-Length"), std::to_string(fake_gzip().size()));
    EXPECT_EQ(header_of(head, "Content-Encoding"), "gzip");
}

TEST_F(StaticSiteTest, AFileWithoutAGzipFormNeverSaysItVaries) {
    const Response r = site_.serve(request_with("/css/site.css", "Accept-Encoding", "gzip"));
    EXPECT_EQ(header_of(r, "Content-Encoding"), "<absent>");
    EXPECT_EQ(header_of(r, "Vary"), "<absent>");
}

// ---- options -------------------------------------------------------------------------

TEST(StaticSiteOptions, CacheControlIsConfigurableAndMayBeOmitted) {
    StaticOptions options;
    options.cache_control = "public, max-age=60";
    StaticSite configured(options);
    ASSERT_TRUE(configured.add("/a.txt", "x", "", nullptr));
    EXPECT_EQ(header_of(configured.serve(request("/a.txt")), "Cache-Control"),
              "public, max-age=60");

    options.cache_control.clear();
    StaticSite silent(options);
    ASSERT_TRUE(silent.add("/a.txt", "x", "", nullptr));
    EXPECT_EQ(header_of(silent.serve(request("/a.txt")), "Cache-Control"), "<absent>");
}

// ---- as the router's fallback ----------------------------------------------------------

TEST_F(StaticSiteTest, WorksAsTheFallbackOfARouterAndTheRoutesWin) {
    Router router;
    ASSERT_TRUE(router.add(Method::kGet, "/api/ping",
                           [](const Request&) { return Response::json(200, "{\"pong\":true}"); }));
    router.set_fallback(site_.handler());

    EXPECT_EQ(router.dispatch(request("/api/ping")).body, "{\"pong\":true}");
    EXPECT_EQ(router.dispatch(request("/")).body, "<html>home</html>");
    EXPECT_EQ(router.dispatch(request("/app.js")).status, 200);
    EXPECT_EQ(router.dispatch(request("/api/nothing")).status, 404);
    EXPECT_EQ(router.dispatch(request("/api/ping", Method::kPost)).status, 405)
        << "a wrong method on an API path is not a file lookup";
    EXPECT_EQ(router.dispatch(request("/index.html", Method::kPost)).status, 405);
    EXPECT_EQ(router.dispatch(request("/index.html", Method::kHead)).status, 200);
}

// ---- threads -----------------------------------------------------------------------------

TEST_F(StaticSiteTest, ManyThreadsMayServeAtOnce) {
    const std::string etag = header_of(site_.serve(request("/css/site.css")), "ETag");
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 5000; ++i) {
                const Response a = site_.serve(request("/css/site.css"));
                const Response b = site_.serve(request_with("/app.js", "Accept-Encoding", "gzip"));
                const Response c =
                    site_.serve(request_with("/css/site.css", "If-None-Match", etag));
                if (a.body != "body{}" || b.body != fake_gzip() || c.status != 304 ||
                    (t == 0 && site_.serve(request("/../x")).status == 200)) {
                    ++wrong;
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_EQ(wrong.load(), 0);
}
