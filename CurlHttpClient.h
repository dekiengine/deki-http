#pragma once

#include "IDekiHttpClient.h"

namespace DekiHttp
{

/// IDekiHttpClient that runs the curl program, for POSIX desktops (Linux,
/// macOS). Implements the whole interface: status codes, request headers and
/// JSON POST.
///
/// Where curl is not installed it runs wget instead, the same way: the stock
/// firmware of Anbernic's handhelds has wget and no curl.
///
/// A subprocess rather than libcurl: this package is compiled into every
/// project that depends on it, and linking libcurl would make a missing
/// libcurl-dev fail the whole project's build. Run as a program, a missing
/// curl is only a logged transport error. The editor's EditorHttpUtils does
/// the same.
///
/// curl runs through fork/execvp with an argv array, never a shell, so URLs,
/// headers and bodies need no quoting and cannot inject commands.
class CurlHttpClient : public IDekiHttpClient
{
public:
    /// The program the requests run.
    enum class Tool
    {
        Auto,  // curl, or wget when curl is not installed (looked for once)
        Curl,
        Wget
    };

    explicit CurlHttpClient(Tool tool = Tool::Auto)
        : m_Tool(tool)
    {
    }
    ~CurlHttpClient() override = default;

    std::string FetchUrl(const std::string& url) override;

    Response Get(const std::string& url, const HeaderList& headers = {}, uint32_t timeoutMs = 15000) override;

    /// curl is told the limit (--max-filesize) and the body is counted as it
    /// comes, so either program is stopped once past it.
    Response GetAtMost(const std::string& url, uint64_t maxBytes, const HeaderList& headers = {},
                       uint32_t timeoutMs = 15000) override;

    Response PostJson(const std::string& url, const std::string& body, const HeaderList& headers = {},
                      uint32_t timeoutMs = 15000) override;

    bool CanDownload() const override;

    int Download(const std::string& url, const std::string& path, const DownloadOptions& options = {}) override;

private:
    // The program this client runs: Auto worked out on first use.
    Tool Program() const;

    Tool m_Tool;
};

}  // namespace DekiHttp
