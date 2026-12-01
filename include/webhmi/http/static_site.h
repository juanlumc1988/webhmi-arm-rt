// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The files of the front end, held in memory and served from there.
//
// Why a snapshot and not a read of the disk on each request:
//
//  - The path of a request is only ever a key into a table built when the site
//    was loaded. Nothing a client sends reaches the file system, so there is no
//    path traversal to get right: "/../etc/passwd" is not a different way to
//    ask for a file, it is a key that is not in the table.
//  - No file-system work (and no page-cache churn) on the web threads, which
//    share a machine with real-time ones.
//  - It is consistent: the files of one release, with ETags computed once. A
//    deployment that replaces them while the process runs is not half seen.
//  - It is the shape the front end has if it is embedded in the binary (E8.4):
//    the same table, filled from the executable instead of a directory.
//  - Thread safety is by construction: serve() only reads. cpp-httplib's own
//    static-file mount is not thread safe (roadmap, E2.5), and is not used.
//
// The cost is the size of the front end in RAM, which the limits of
// load_directory() cap. Changing the files means restarting the daemon.
//
// Load first, then serve: add() and load_directory() must not run while
// another thread is in serve().

#ifndef WEBHMI_HTTP_STATIC_SITE_H
#define WEBHMI_HTTP_STATIC_SITE_H

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

struct StaticOptions {
    // What a path that ends in '/' is taken to ask for: "/" is "/index.html".
    std::string index = "index.html";

    // The Cache-Control of every response; empty sends none. "no-cache" does not
    // mean "do not keep": it means "ask first", and the ETag makes asking cheap
    // (a 304 with no body). It is the safe default for a front end whose files
    // change with each release and, unless built with hashed names, keep their
    // names.
    std::string cache_control = "no-cache";
};

// Bounds on what load_directory() reads, so a mistake (the wrong directory, a
// log file in the web root) is an error at start-up and not the process growing
// until the kernel kills it. A front end within the size budget is far below all
// three.
struct StaticLimits {
    std::size_t max_files       = 4096;
    std::size_t max_file_bytes  = std::size_t{4} * 1024 * 1024;
    std::size_t max_total_bytes = std::size_t{32} * 1024 * 1024;
};

struct LoadReport {
    std::size_t files = 0;  // served paths; a file and its .gz count once
    std::size_t bytes = 0;  // held in memory, the .gz variants included
    // What was left out, one line each, with the reason: a file is only left out
    // for what it is (hidden, not a regular file, a link out of the root, a name
    // that cannot be requested). Running into a limit or failing to read is an
    // error, not a skip.
    std::vector<std::string> skipped;
};

class StaticSite {
public:
    explicit StaticSite(StaticOptions options = StaticOptions());

    // Adds the file served at `path` ("/app.js": a leading '/', no empty, "."
    // or ".." segment, no control character). `gzip` is its precompressed form,
    // or empty. The gzip form is kept only if it is smaller (a client is never
    // sent more bytes for compressing) and is refused if it does not begin like
    // gzip data, which would make every browser fail on a file that is only
    // mislabelled. False, with the reason in `*error`, if the path is not valid,
    // is already there, or the gzip form is refused; nothing is added then.
    bool add(const std::string& path, std::string content, std::string gzip, std::string* error);

    // Adds every file under `root`, recursively:
    //
    //  - "dir/app.js" is served at "/dir/app.js", with the type its extension
    //    gives. If "dir/app.js.gz" exists beside it, that is its precompressed
    //    form and not a file of its own.
    //  - Hidden files and directories (a name that begins with '.') are left
    //    out: .git, .env and the like are not served by accident.
    //  - A link to a file inside the root is served under the link's name; one
    //    that leaves the root is left out, and so is any link to a directory:
    //    directory links are not followed, which also rules out loops.
    //
    // All or nothing: on failure (the root is not a readable directory, there is
    // nothing to serve, a limit is exceeded, a file cannot be read or changes
    // while it is read) the site is as it was and `*error` says why.
    bool load_directory(const std::string& root, const StaticLimits& limits, LoadReport* report,
                        std::string* error);

    // GET and HEAD of a file. Other methods on a file are a 405 (Allow: GET,
    // HEAD); a path that is not a file is the same 404 as the router's. A
    // request is answered:
    //
    //  200  the file; with the gzip form and `Content-Encoding: gzip` if there is
    //       one and the client accepts it, and `Vary: Accept-Encoding` whenever
    //       there is one, whichever was sent
    //  304  `If-None-Match` has the ETag of what would have been sent; no body
    //  400  the path is not correctly percent-encoded
    //
    // Range requests are not supported: the whole file is sent.
    Response serve(const Request& request) const;

    // serve(), as a handler of a Router::set_fallback(). The site must outlive it.
    Handler handler() const;

    std::size_t file_count() const { return files_.size(); }

    // Bytes held, identity and gzip forms together.
    std::size_t byte_count() const { return bytes_; }

    // Whether `path` can be the path of a file of a site. Public so that the
    // loader and the tests use the one rule.
    static bool valid_path(const std::string& path);

private:
    struct Entry {
        std::string content;
        std::string type;
        std::string etag;
        std::string gzip;  // empty if there is no gzip form
        std::string gzip_etag;
    };

    StaticOptions options_;
    std::map<std::string, Entry> files_;
    std::size_t bytes_ = 0;
};

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_STATIC_SITE_H
