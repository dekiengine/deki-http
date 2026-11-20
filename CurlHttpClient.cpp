#include "CurlHttpClient.h"
#include <deki/LogSystem.h>

#if !defined(_WIN32) && !defined(ESP32) && !defined(ESP_PLATFORM)
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace DekiHttp
{

// This client runs the curl program, so it needs fork/exec and a filesystem
// with curl on it. ESP32 has neither and uses ESPIDFHttpClient from
// deki-esp32-integration, as Windows uses WinHttpClient. ESP_PLATFORM also
// covers a Tactility app, which is built with ESP-IDF but without ESP32.
#if !defined(_WIN32) && !defined(ESP32) && !defined(ESP_PLATFORM)

namespace
{

// Separates the response body from the status code curl appends with
// --write-out. A body can end in digits or newlines, so the split is at the
// last occurrence of a token that real content will not contain.
constexpr const char* kStatusMarker = "\n__deki_http_status__:";

/// Runs curl with `args` as its argv (after argv[0]), with no shell, and
/// collects its output. `stdinData`, when set, is piped to curl's stdin.
/// `whileRunning`, when set, is called about ten times a second until curl
/// ends; returning false stops curl. Returns true if curl started and exited
/// with 0.
bool RunCurl(const std::vector<std::string>& args, const std::string* stdinData, std::string& outStdout,
             const std::function<bool()>* whileRunning = nullptr)
{
    outStdout.clear();

    int outPipe[2] = { -1, -1 };
    int inPipe[2] = { -1, -1 };

    if (pipe(outPipe) != 0)
    {
        DEKI_LOG_ERROR("[deki-http] pipe() failed: %s", strerror(errno));
        return false;
    }
    if (stdinData && pipe(inPipe) != 0)
    {
        DEKI_LOG_ERROR("[deki-http] pipe() failed: %s", strerror(errno));
        close(outPipe[0]);
        close(outPipe[1]);
        return false;
    }

    // argv; the pointers are into `args`, which outlives the call.
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("curl"));
    for (const auto& a : args)
    {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0)
    {
        DEKI_LOG_ERROR("[deki-http] fork() failed: %s", strerror(errno));
        close(outPipe[0]);
        close(outPipe[1]);
        if (stdinData)
        {
            close(inPipe[0]);
            close(inPipe[1]);
        }
        return false;
    }

    if (pid == 0)
    {
        // Child. Only async-signal-safe calls from here to execvp.
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(outPipe[1], STDERR_FILENO);
        close(outPipe[0]);
        close(outPipe[1]);

        if (stdinData)
        {
            dup2(inPipe[0], STDIN_FILENO);
            close(inPipe[0]);
            close(inPipe[1]);
        }

        execvp("curl", argv.data());
        _exit(127);  // exec failed: curl not installed or not on PATH
    }

    // Parent.
    close(outPipe[1]);

    if (stdinData)
    {
        close(inPipe[0]);
        // curl can exit early (bad URL, timeout) with nobody reading this
        // pipe, and the default SIGPIPE would kill the editor instead of
        // failing the write. Ignored while writing.
        struct sigaction ignore{}, previous{};
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        sigaction(SIGPIPE, &ignore, &previous);

        size_t written = 0;
        while (written < stdinData->size())
        {
            const ssize_t n = write(inPipe[1], stdinData->data() + written, stdinData->size() - written);
            if (n <= 0)
            {
                if (n < 0 && errno == EINTR)
                {
                    continue;
                }
                break;
            }
            written += static_cast<size_t>(n);
        }

        sigaction(SIGPIPE, &previous, nullptr);
        close(inPipe[1]);
    }

    char buffer[4096];
    bool stopped = false;
    for (;;)
    {
        if (whileRunning)
        {
            pollfd ready{ outPipe[0], POLLIN, 0 };
            const int polled = poll(&ready, 1, 100);
            if (!stopped && !(*whileRunning)())
            {
                // Asked to stop: end curl, then read what is left until its end.
                kill(pid, SIGTERM);
                stopped = true;
            }
            if (polled == 0 || (polled < 0 && errno == EINTR))
            {
                continue;
            }
        }
        const ssize_t n = read(outPipe[0], buffer, sizeof(buffer));
        if (n == 0)
        {
            break;
        }
        if (n < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        outStdout.append(buffer, static_cast<size_t>(n));
    }
    close(outPipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
    if (stopped)
    {
        return false;
    }

    if (!WIFEXITED(status))
    {
        DEKI_LOG_WARNING("[deki-http] curl terminated abnormally");
        return false;
    }

    const int code = WEXITSTATUS(status);
    if (code == 127)
    {
        DEKI_LOG_ERROR("[deki-http] 'curl' not found on PATH — install curl to enable "
                       "HTTP on this platform");
        return false;
    }
    if (code != 0)
    {
        // curl writes its error to stderr, which is merged into stdout.
        DEKI_LOG_WARNING("[deki-http] curl exited %d: %s", code, outStdout.c_str());
        return false;
    }
    return true;
}

/// Splits curl's output into the body and the status code.
IDekiHttpClient::Response SplitStatus(const std::string& raw)
{
    IDekiHttpClient::Response r;

    const size_t marker = raw.rfind(kStatusMarker);
    if (marker == std::string::npos)
    {
        // No marker: curl produced nothing usable (already logged by RunCurl).
        r.body = raw;
        return r;
    }

    r.body = raw.substr(0, marker);
    const std::string codeText = raw.substr(marker + strlen(kStatusMarker));
    r.status = std::atoi(codeText.c_str());
    if (r.status == 0)
    {
        r.status = -1;
    }
    return r;
}

/// Flags every request uses.
void AppendCommonArgs(std::vector<std::string>& args, const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
{
    args.push_back("-sS");  // quiet, but still report errors
    args.push_back("-L");   // follow redirects
    args.push_back("--max-time");
    args.push_back(std::to_string((timeoutMs + 999) / 1000));  // curl wants seconds
    args.push_back("--write-out");
    args.push_back(std::string(kStatusMarker) + "%{http_code}");

    for (const auto& [name, value] : headers)
    {
        args.push_back("-H");
        args.push_back(name + ": " + value);
    }
}

}  // namespace

std::string CurlHttpClient::FetchUrl(const std::string& url)
{
    const Response r = Get(url);
    // FetchUrl returns an empty string on any failure, including non-2xx.
    if (r.status < 200 || r.status > 299)
    {
        return "";
    }
    return r.body;
}

IDekiHttpClient::Response CurlHttpClient::Get(const std::string& url, const HeaderList& headers, uint32_t timeoutMs)
{
    std::vector<std::string> args;
    AppendCommonArgs(args, headers, timeoutMs);
    args.push_back("--");  // no more flags; a URL starting with '-' is still a URL
    args.push_back(url);

    std::string raw;
    if (!RunCurl(args, nullptr, raw))
    {
        return {};  // status -1, empty body
    }

    return SplitStatus(raw);
}

IDekiHttpClient::Response CurlHttpClient::PostJson(const std::string& url, const std::string& body,
                                                   const HeaderList& headers, uint32_t timeoutMs)
{
    std::vector<std::string> args;
    AppendCommonArgs(args, headers, timeoutMs);
    args.push_back("-H");
    args.push_back("Content-Type: application/json");
    args.push_back("-X");
    args.push_back("POST");
    args.push_back("--data-binary");
    args.push_back("@-");  // read the body from stdin, so it needs no escaping
    args.push_back("--");
    args.push_back(url);

    std::string raw;
    if (!RunCurl(args, &body, raw))
    {
        return {};
    }

    return SplitStatus(raw);
}

bool CurlHttpClient::CanDownload() const
{
    return true;
}

int CurlHttpClient::Download(const std::string& url, const std::string& path, const DownloadOptions& options)
{
    const std::string part = path + ".part";
    unlink(part.c_str());
    const std::string stallSeconds = std::to_string((options.stallTimeoutMs + 999) / 1000);

    std::vector<std::string> args;
    args.push_back("-sS");
    args.push_back("-L");
    args.push_back("--connect-timeout");
    args.push_back(stallSeconds);
    // Below one byte a second for that long is a stall.
    args.push_back("--speed-limit");
    args.push_back("1");
    args.push_back("--speed-time");
    args.push_back(stallSeconds);
    if (options.maxBytes > 0)
    {
        args.push_back("--max-filesize");
        args.push_back(std::to_string(options.maxBytes));
    }
    args.push_back("--write-out");
    args.push_back(std::string(kStatusMarker) + "%{http_code}");
    for (const auto& [name, value] : options.headers)
    {
        args.push_back("-H");
        args.push_back(name + ": " + value);
    }
    args.push_back("-o");
    args.push_back(part);
    args.push_back("--");
    args.push_back(url);

    const auto sizeOfPart = [&part]() -> uint64_t
    {
        struct stat info{};
        return stat(part.c_str(), &info) == 0 ? static_cast<uint64_t>(info.st_size) : 0;
    };
    uint64_t reported = 0;
    bool tooLarge = false;
    const std::function<bool()> watch = [&]()
    {
        if (options.cancel && options.cancel->load())
        {
            return false;
        }
        const uint64_t received = sizeOfPart();
        if (options.maxBytes > 0 && received > options.maxBytes)
        {
            tooLarge = true;
            return false;
        }
        if (options.progress && received != reported)
        {
            reported = received;
            options.progress(received, 0);
        }
        return true;
    };

    std::string raw;
    const bool ran = RunCurl(args, nullptr, raw, &watch);
    const Response response = ran ? SplitStatus(raw) : Response{};
    const uint64_t received = sizeOfPart();
    if (!ran || response.status < 200 || response.status > 299 || (options.maxBytes > 0 && received > options.maxBytes))
    {
        if (tooLarge)
        {
            DEKI_LOG_WARNING("[deki-http] %s is larger than %llu bytes; not kept", url.c_str(),
                             static_cast<unsigned long long>(options.maxBytes));
        }
        unlink(part.c_str());
        return ran ? response.status : -1;
    }
    if (options.progress)
    {
        options.progress(received, received);
    }
    if (std::rename(part.c_str(), path.c_str()) != 0)
    {
        DEKI_LOG_WARNING("[deki-http] could not put the download in place at %s: %s", path.c_str(), strerror(errno));
        unlink(part.c_str());
        return -1;
    }
    return response.status;
}

#else  // _WIN32, ESP32 or ESP-IDF

// Those platforms have their own client; here this file has only stubs, so
// the package keeps one source list on every platform.

std::string CurlHttpClient::FetchUrl(const std::string& /*url*/)
{
    DEKI_LOG_ERROR("[deki-http] CurlHttpClient is not used on this platform");
    return "";
}

IDekiHttpClient::Response CurlHttpClient::Get(const std::string&, const HeaderList&, uint32_t)
{
    return {};
}

IDekiHttpClient::Response CurlHttpClient::PostJson(const std::string&, const std::string&, const HeaderList&, uint32_t)
{
    return {};
}

bool CurlHttpClient::CanDownload() const
{
    return false;
}

int CurlHttpClient::Download(const std::string&, const std::string&, const DownloadOptions&)
{
    return -1;
}

#endif  // !_WIN32 && !ESP32 && !ESP_PLATFORM

}  // namespace DekiHttp
