#include "DekiHttp.h"

namespace DekiHttp
{

namespace
{
IDekiHttpClient* s_Current = nullptr;
}

void SetCurrent(IDekiHttpClient* client)
{
    s_Current = client;
}

IDekiHttpClient* GetCurrent()
{
    return s_Current;
}

std::string FetchUrl(const std::string& url)
{
    if (!s_Current)
    {
        return "";
    }
    return s_Current->FetchUrl(url);
}

IDekiHttpClient::Response Get(const std::string& url, const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
{
    if (!s_Current)
    {
        return {};
    }
    return s_Current->Get(url, headers, timeoutMs);
}

IDekiHttpClient::Response GetAtMost(const std::string& url, uint64_t maxBytes,
                                    const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
{
    if (!s_Current)
    {
        return {};
    }
    return s_Current->GetAtMost(url, maxBytes, headers, timeoutMs);
}

IDekiHttpClient::Response PostJson(const std::string& url, const std::string& body,
                                   const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
{
    if (!s_Current)
    {
        return {};
    }
    return s_Current->PostJson(url, body, headers, timeoutMs);
}

int Download(const std::string& url, const std::string& path, const IDekiHttpClient::DownloadOptions& options)
{
    if (!s_Current || !s_Current->CanDownload())
    {
        return -1;
    }
    return s_Current->Download(url, path, options);
}

}  // namespace DekiHttp
