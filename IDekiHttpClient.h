#pragma once

#include <atomic>
#include <cstdint>  // uint32_t in the Get/PostJson signatures below
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace DekiHttp
{

/// How a download goes (IDekiHttpClient::Download). Every part may be left as
/// it is. Outside the class, so `= {}` can be its default argument there.
struct HttpDownloadOptions
{
    /// Request headers.
    std::vector<std::pair<std::string, std::string>> headers;

    /// Give up when nothing arrives for this long. The whole download may
    /// take longer: a large file on a slow link is not an error.
    uint32_t stallTimeoutMs = 30000;

    /// Refuse a body larger than this, in bytes; 0 for no limit. A caller that
    /// knows the size (a store catalog lists it) passes it, so a server cannot
    /// fill the disk.
    uint64_t maxBytes = 0;

    /// Called now and then on the downloading thread with the bytes so far and
    /// the total (0 when the server does not say).
    std::function<void(uint64_t received, uint64_t total)> progress;

    /// Set to true from any thread to stop the download.
    const std::atomic<bool>* cancel = nullptr;
};

/// HTTP client interface.
///
/// Implementations live in platform integration packages and register with
/// DekiHttp at boot. Users get the active client through DekiHttp and never
/// include an implementation's header.
///
/// Every implementation fails the same way:
///   - Network, DNS or TLS error: Response.status is -1, body empty.
///   - Non-2xx: Response.status holds the code; the body may be empty or hold
///     the server's error payload.
/// Implementations log the details.
class IDekiHttpClient
{
public:
    virtual ~IDekiHttpClient() = default;

    struct Response
    {
        int status = -1;    // HTTP status, or -1 on transport error
        std::string body;   // response body (may be empty on failure)
        std::string error;  // why it failed, in a few words, when the client knows
    };

    using HeaderList = std::vector<std::pair<std::string, std::string>>;

    /// Blocking GET that returns the body, or an empty string on any failure
    /// (transport error, non-2xx). The older call; Get() also gives the status.
    virtual std::string FetchUrl(const std::string& url) = 0;

    /// Blocking GET with request headers. The default calls FetchUrl(),
    /// ignores the headers, and reports 200 or -1; real HTTP stacks override it
    /// to give the status, body and headers.
    virtual Response Get(const std::string& url, [[maybe_unused]] const HeaderList& headers = {},
                         [[maybe_unused]] uint32_t timeoutMs = 15000)
    {
        Response r;
        r.body = FetchUrl(url);
        r.status = r.body.empty() ? -1 : 200;
        return r;
    }

    /// Get() refusing a body larger than `maxBytes`: status -1, no body, and
    /// `error` says it was too large. 0 means no limit, as Get(). For an
    /// answer from a server not trusted to keep it small (a store's catalog).
    ///
    /// The default calls Get() and measures the body after, so all of it is
    /// held first; the clients in this package and Tactility's override it to
    /// stop reading once past the limit.
    virtual Response GetAtMost(const std::string& url, uint64_t maxBytes, const HeaderList& headers = {},
                               uint32_t timeoutMs = 15000)
    {
        Response r = Get(url, headers, timeoutMs);
        if (maxBytes > 0 && r.body.size() > maxBytes)
        {
            r = {};
            r.error = "the answer was too large";
        }
        return r;
    }

    /// Blocking POST of a JSON body; implementations set Content-Type:
    /// application/json. The default returns a transport error, so a client
    /// that does not override it fails visibly instead of seeming to succeed.
    virtual Response PostJson([[maybe_unused]] const std::string& url, [[maybe_unused]] const std::string& body,
                              [[maybe_unused]] const HeaderList& headers = {},
                              [[maybe_unused]] uint32_t timeoutMs = 15000)
    {
        return {};
    }

    using DownloadOptions = HttpDownloadOptions;

    /// Whether Download() works with this client.
    virtual bool CanDownload() const { return false; }

    /// Blocking GET that writes the body to the file `path` as it arrives,
    /// never holding it in memory. The body goes to `path` + ".part" first and
    /// becomes `path` only when the whole of a 2xx answer arrived; on anything
    /// else the part file is deleted and `path` is left as it was. The folder
    /// of `path` must exist.
    ///
    /// Returns the status: the HTTP status as sent (the body of a non-2xx
    /// answer is not kept), or -1 on a transport error, a stall, a cancel, a
    /// body over `maxBytes`, or a file that could not be written. The default
    /// returns -1: a client that cannot download says so (CanDownload).
    virtual int Download([[maybe_unused]] const std::string& url, [[maybe_unused]] const std::string& path,
                         [[maybe_unused]] const DownloadOptions& options = {})
    {
        return -1;
    }
};

}  // namespace DekiHttp
