// The desktop HTTP client against a real server on localhost: the platform's
// own client (WinHttpClient on Windows, CurlHttpClient elsewhere), so these are
// the requests a game makes, minus the internet. Elsewhere every test runs
// twice, with curl and with wget, which a device without curl runs instead.
//
// Every client has to fail the same way (IDekiHttpClient): -1 on a transport
// error, the status as sent otherwise, and FetchUrl empty on anything but 2xx.
// The server is cpp-httplib, which the editor already fetches.

#include <gtest/gtest.h>

#include <httplib.h>

#include "DekiHttp.h"
#ifdef _WIN32
#include "WinHttpClient.h"
#else
#include "CurlHttpClient.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace DekiHttp;

namespace
{

#ifdef _WIN32
using PlatformClient = WinHttpClient;
using ClientParam = int;  // one client
#else
using PlatformClient = CurlHttpClient;
using ClientParam = CurlHttpClient::Tool;
#endif

class HttpClientTest : public ::testing::TestWithParam<ClientParam>
{
protected:
    void SetUp() override
    {
        // Ends in a newline and digits on purpose: the curl client finds the
        // status after the body, and a body that looks like one must not move it.
        m_Server.Get("/hello", [](const httplib::Request&, httplib::Response& res)
                     { res.set_content("hello\n200", "text/plain"); });
        m_Server.Get("/missing",
                     [](const httplib::Request&, httplib::Response& res)
                     {
                         res.status = 404;
                         res.set_content("no such page", "text/plain");
                     });
        m_Server.Get("/empty", [](const httplib::Request&, httplib::Response& res) { res.status = 204; });
        m_Server.Get("/header", [](const httplib::Request& req, httplib::Response& res)
                     { res.set_content(req.get_header_value("X-Deki"), "text/plain"); });
        m_Server.Get("/query", [](const httplib::Request& req, httplib::Response& res)
                     { res.set_content(req.get_param_value("q"), "text/plain"); });
        m_Server.Get("/moved", [](const httplib::Request&, httplib::Response& res) { res.set_redirect("/hello"); });
        // Answers only once the test is over (or after 30 s), so the client's
        // timeout is what ends the request, and teardown does not wait.
        m_Server.Get("/slow",
                     [this](const httplib::Request&, httplib::Response& res)
                     {
                         std::unique_lock<std::mutex> lock(m_SlowMutex);
                         m_SlowCv.wait_for(lock, std::chrono::seconds(30), [this] { return m_SlowReleased; });
                         res.set_content("late", "text/plain");
                     });
        m_Server.Post("/echo",
                      [](const httplib::Request& req, httplib::Response& res)
                      {
                          res.status = 201;
                          res.set_content(req.get_header_value("Content-Type") + "|" + req.body, "text/plain");
                      });

        // A file of 300 KiB that is not all one byte, so a piece in the wrong
        // place shows.
        m_Server.Get("/file", [](const httplib::Request&, httplib::Response& res)
                     { res.set_content(FileBytes(), "application/octet-stream"); });
        // The same in 4 KiB pieces with a pause after each, and no length, so
        // a test has time to stop it halfway.
        m_Server.Get("/trickle",
                     [](const httplib::Request&, httplib::Response& res)
                     {
                         res.set_chunked_content_provider(
                             "application/octet-stream",
                             [](size_t offset, httplib::DataSink& sink)
                             {
                                 const std::string all = FileBytes();
                                 if (offset >= all.size())
                                 {
                                     sink.done();
                                     return true;
                                 }
                                 std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                 const size_t n = std::min<size_t>(4096, all.size() - offset);
                                 return sink.write(all.data() + offset, n);
                             });
                     });

        m_Port = m_Server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(m_Port, 0);
        m_Thread = std::thread([this] { m_Server.listen_after_bind(); });
        m_Server.wait_until_ready();
    }

    void TearDown() override
    {
        {
            std::lock_guard<std::mutex> lock(m_SlowMutex);
            m_SlowReleased = true;
        }
        m_SlowCv.notify_all();
        m_Server.stop();
        if (m_Thread.joinable())
        {
            m_Thread.join();
        }
    }

    std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(m_Port) + path; }

    static std::string FileBytes()
    {
        std::string bytes(300 * 1024, '\0');
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            bytes[i] = static_cast<char>((i * 7 + i / 251) & 0xFF);
        }
        return bytes;
    }

#ifdef _WIN32
    PlatformClient client;
#else
    PlatformClient client{ GetParam() };
#endif

private:
    httplib::Server m_Server;
    std::thread m_Thread;
    int m_Port = 0;
    std::mutex m_SlowMutex;
    std::condition_variable m_SlowCv;
    bool m_SlowReleased = false;
};

}  // namespace

TEST_P(HttpClientTest, GetReturnsStatusAndBody)
{
    const auto r = client.Get(Url("/hello"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "hello\n200");
}

TEST_P(HttpClientTest, ANon2xxStatusIsReportedWithItsBody)
{
    const auto r = client.Get(Url("/missing"));
    EXPECT_EQ(r.status, 404);
    EXPECT_EQ(r.body, "no such page");
}

TEST_P(HttpClientTest, AnEmptySuccessIsStillASuccess)
{
    const auto r = client.Get(Url("/empty"));
    EXPECT_EQ(r.status, 204);
    EXPECT_EQ(r.body, "");
}

TEST_P(HttpClientTest, GetAtMostRefusesABodyOverItsLimit)
{
    const auto large = client.GetAtMost(Url("/file"), 100 * 1024);
    EXPECT_EQ(large.status, -1);
    EXPECT_EQ(large.body, "");
    EXPECT_FALSE(large.error.empty());

    // No length: stopped as it comes, not once all of it is here.
    const auto started = std::chrono::steady_clock::now();
    const auto trickle = client.GetAtMost(Url("/trickle"), 100 * 1024);
    EXPECT_EQ(trickle.status, -1);
    EXPECT_EQ(trickle.body, "");
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(1200))
        << "75 pieces of 20 ms each would take 1.5 s; the limit is past the 25th";

    const auto exact = client.GetAtMost(Url("/file"), FileBytes().size());
    EXPECT_EQ(exact.status, 200) << "exactly the limit is fine";
    EXPECT_EQ(exact.body, FileBytes());
    const auto none = client.GetAtMost(Url("/hello"), 0);
    EXPECT_EQ(none.status, 200) << "0 is no limit";
    EXPECT_EQ(none.body, "hello\n200");
    const auto missing = client.GetAtMost(Url("/missing"), 100);
    EXPECT_EQ(missing.status, 404);
    EXPECT_EQ(missing.body, "no such page");
}

TEST_P(HttpClientTest, FetchUrlIsEmptyOnAnythingButSuccess)
{
    EXPECT_EQ(client.FetchUrl(Url("/hello")), "hello\n200");
    EXPECT_EQ(client.FetchUrl(Url("/missing")), "");
}

TEST_P(HttpClientTest, RequestHeadersAreSent)
{
    const auto r = client.Get(Url("/header"), { { "X-Deki", "engine" } });
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "engine");
}

TEST_P(HttpClientTest, TheQueryStringIsSent)
{
    const auto r = client.Get(Url("/query?q=value"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "value");
}

TEST_P(HttpClientTest, RedirectsAreFollowed)
{
    const auto r = client.Get(Url("/moved"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "hello\n200");
}

TEST_P(HttpClientTest, PostJsonSendsTheBodyAsJson)
{
    const std::string json = R"({"score":42,"name":"a \"quoted\" name"})";
    const auto r = client.PostJson(Url("/echo"), json);
    EXPECT_EQ(r.status, 201);
    EXPECT_EQ(r.body, "application/json|" + json);
}

TEST_P(HttpClientTest, NothingListeningIsATransportError)
{
    // Port 1 on localhost: reserved, and nothing listens there.
    const auto r = client.Get("http://127.0.0.1:1/hello", {}, 3000);
    EXPECT_EQ(r.status, -1);
    EXPECT_EQ(client.FetchUrl("http://127.0.0.1:1/hello"), "");
}

TEST_P(HttpClientTest, ATimeoutIsATransportError)
{
    // Not timed to the millisecond: WinHTTP was measured ending a 1 s request
    // after about 4 s. What matters is that the call returns as a transport
    // error instead of waiting on the server.
    const auto r = client.Get(Url("/slow"), {}, 1000);
    EXPECT_EQ(r.status, -1);
}

// --- Downloads to a file ---

namespace
{

// A folder of its own for each test, removed after.
class DownloadFolder
{
public:
    DownloadFolder()
    {
        m_Path = std::filesystem::temp_directory_path() /
                 ("deki-http-download-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(m_Path);
    }
    ~DownloadFolder()
    {
        std::error_code ec;
        std::filesystem::remove_all(m_Path, ec);
    }
    std::string File(const char* name) const { return (m_Path / name).string(); }

private:
    std::filesystem::path m_Path;
};

std::string ReadAll(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void WriteAll(const std::string& path, const std::string& text)
{
    std::ofstream(path, std::ios::binary) << text;
}

}  // namespace

TEST_P(HttpClientTest, ADownloadIsWrittenToItsFile)
{
    DownloadFolder folder;
    const std::string path = folder.File("app.zip");
    std::vector<std::pair<uint64_t, uint64_t>> progress;
    IDekiHttpClient::DownloadOptions options;
    options.progress = [&](uint64_t received, uint64_t total) { progress.emplace_back(received, total); };
    EXPECT_TRUE(client.CanDownload());
    EXPECT_EQ(client.Download(Url("/file"), path, options), 200);
    EXPECT_EQ(ReadAll(path), FileBytes());
    EXPECT_FALSE(std::filesystem::exists(path + ".part"));
    // Progress only grows, and ends with the whole file.
    ASSERT_FALSE(progress.empty());
    for (size_t i = 1; i < progress.size(); ++i)
    {
        EXPECT_GE(progress[i].first, progress[i - 1].first);
    }
    EXPECT_EQ(progress.back().first, FileBytes().size());
    EXPECT_EQ(progress.back().second, FileBytes().size());
}

TEST_P(HttpClientTest, AFailedDownloadLeavesTheOldFile)
{
    DownloadFolder folder;
    const std::string path = folder.File("app.zip");
    WriteAll(path, "the old version");
    EXPECT_EQ(client.Download(Url("/missing"), path), 404);
    EXPECT_EQ(ReadAll(path), "the old version");
    EXPECT_FALSE(std::filesystem::exists(path + ".part"));
    EXPECT_EQ(client.Download("http://127.0.0.1:1/file", path), -1);
    EXPECT_EQ(ReadAll(path), "the old version");
}

TEST_P(HttpClientTest, ADownloadOverItsLimitIsNotKept)
{
    DownloadFolder folder;
    const std::string path = folder.File("app.zip");
    IDekiHttpClient::DownloadOptions options;
    options.maxBytes = 100 * 1024;
    EXPECT_EQ(client.Download(Url("/file"), path, options), -1);
    EXPECT_EQ(client.Download(Url("/trickle"), path, options), -1) << "a body with no length is stopped too";
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(std::filesystem::exists(path + ".part"));
    options.maxBytes = FileBytes().size();
    EXPECT_EQ(client.Download(Url("/file"), path, options), 200) << "exactly the limit is fine";
}

TEST_P(HttpClientTest, ACancelledDownloadLeavesNoFile)
{
    DownloadFolder folder;
    const std::string path = folder.File("app.zip");
    std::atomic<bool> cancel{ false };
    IDekiHttpClient::DownloadOptions options;
    options.cancel = &cancel;
    options.progress = [&](uint64_t received, uint64_t) { cancel = cancel || received > 0; };
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(client.Download(Url("/trickle"), path, options), -1);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(1))
        << "75 pieces of 20 ms each would take 1.5 s";
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(std::filesystem::exists(path + ".part"));
}

#ifdef _WIN32
INSTANTIATE_TEST_SUITE_P(WinHttp, HttpClientTest, ::testing::Values(0));
#else
INSTANTIATE_TEST_SUITE_P(Programs, HttpClientTest,
                         ::testing::Values(CurlHttpClient::Tool::Curl, CurlHttpClient::Tool::Wget),
                         [](const ::testing::TestParamInfo<ClientParam>& info)
                         { return info.param == CurlHttpClient::Tool::Curl ? "Curl" : "Wget"; });
#endif

// --- The DekiHttp calls, which go to whichever client is current ---

namespace
{

class RecordingClient : public IDekiHttpClient
{
public:
    std::string lastUrl;
    std::string lastBody;
    HeaderList lastHeaders;
    uint32_t lastTimeout = 0;

    std::string FetchUrl(const std::string& url) override
    {
        lastUrl = url;
        return "fetched";
    }
    Response Get(const std::string& url, const HeaderList& headers, uint32_t timeoutMs) override
    {
        lastUrl = url;
        lastHeaders = headers;
        lastTimeout = timeoutMs;
        return { 200, "got" };
    }
    Response PostJson(const std::string& url, const std::string& body, const HeaderList& headers,
                      uint32_t timeoutMs) override
    {
        lastUrl = url;
        lastBody = body;
        lastHeaders = headers;
        lastTimeout = timeoutMs;
        return { 201, "posted" };
    }
};

class MinimalClient : public IDekiHttpClient
{
public:
    std::string body;
    std::string FetchUrl(const std::string&) override { return body; }
};

}  // namespace

TEST(DekiHttp, WithNoClientEveryCallFails)
{
    SetCurrent(nullptr);
    EXPECT_EQ(GetCurrent(), nullptr);
    EXPECT_EQ(FetchUrl("http://example.com"), "");
    EXPECT_EQ(Get("http://example.com").status, -1);
    EXPECT_EQ(PostJson("http://example.com", "{}").status, -1);
}

TEST(DekiHttp, CallsGoToTheCurrentClient)
{
    RecordingClient rec;
    SetCurrent(&rec);
    EXPECT_EQ(FetchUrl("u1"), "fetched");
    EXPECT_EQ(rec.lastUrl, "u1");

    const auto g = Get("u2", { { "A", "b" } }, 1234);
    EXPECT_EQ(g.status, 200);
    EXPECT_EQ(rec.lastUrl, "u2");
    ASSERT_EQ(rec.lastHeaders.size(), 1u);
    EXPECT_EQ(rec.lastHeaders[0].first, "A");
    EXPECT_EQ(rec.lastTimeout, 1234u);

    const auto p = PostJson("u3", "{}");
    EXPECT_EQ(p.status, 201);
    EXPECT_EQ(rec.lastBody, "{}");
    EXPECT_EQ(rec.lastTimeout, 15000u);  // the default

    // A client without its own GetAtMost: Get, measured after.
    const auto small = GetAtMost("u4", 3, { { "C", "d" } }, 4321);
    EXPECT_EQ(small.status, 200);
    EXPECT_EQ(small.body, "got");
    EXPECT_EQ(rec.lastUrl, "u4");
    EXPECT_EQ(rec.lastTimeout, 4321u);
    const auto large = GetAtMost("u5", 2);
    EXPECT_EQ(large.status, -1);
    EXPECT_EQ(large.body, "");
    EXPECT_FALSE(large.error.empty());
    EXPECT_EQ(GetAtMost("u6", 0).status, 200);
    SetCurrent(nullptr);
    EXPECT_EQ(GetAtMost("u7", 10).status, -1);
}

TEST(DekiHttp, TheInterfaceDefaultsFailVisibly)
{
    // A client that only implements FetchUrl: Get reports what it can, and
    // PostJson is a transport error rather than a silent success.
    MinimalClient minimal;
    minimal.body = "data";
    EXPECT_EQ(minimal.Get("u").status, 200);
    EXPECT_EQ(minimal.Get("u").body, "data");
    minimal.body.clear();
    EXPECT_EQ(minimal.Get("u").status, -1);
    EXPECT_EQ(minimal.PostJson("u", "{}").status, -1);
    // And it cannot download: it says so, and the call fails.
    EXPECT_FALSE(minimal.CanDownload());
    EXPECT_EQ(minimal.Download("u", "file"), -1);
    SetCurrent(&minimal);
    EXPECT_EQ(Download("u", "file"), -1);
    SetCurrent(nullptr);
    EXPECT_EQ(Download("u", "file"), -1);
}
