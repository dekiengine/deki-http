#include "CurlHttpClient.h"
#include <deki/LogSystem.h>

#if !defined(_WIN32) && !defined(ESP32) && !defined(ESP_PLATFORM)
#include <atomic>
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

// This client runs the curl program (or wget), so it needs fork/exec and a
// filesystem with one of them on it. ESP32 has neither and uses
// ESPIDFHttpClient from deki-esp32-integration, as Windows uses WinHttpClient.
// ESP_PLATFORM also covers a Tactility app, which is built with ESP-IDF but
// without ESP32.
#if !defined(_WIN32) && !defined(ESP32) && !defined(ESP_PLATFORM)

namespace
{

// Separates the response body from the status code curl appends with
// --write-out. A body can end in digits or newlines, so the split is at the
// last occurrence of a token that real content will not contain.
constexpr const char* kStatusMarker = "\n__deki_http_status__:";

// RunProgram's results besides the program's own exit code.
constexpr int kDidNotRun = -1;  // no pipe or fork, or it ended abnormally
constexpr int kStopped = -2;    // `whileRunning` asked it to stop
constexpr int kTooLarge = -3;   // it wrote more than `maxStdout`, and was stopped
constexpr int kNotFound = 127;  // the shell's code for a program not on PATH

// wget's exit code for a server that answered with an error status (4xx,
// 5xx): the request went through, and the status is what to report.
constexpr int kWgetServerError = 8;

// curl's exit code for a body over --max-filesize.
constexpr int kCurlTooLarge = 63;

constexpr const char* kTooLargeError = "the answer was too large";

// A body wget sends as an argument: argv has room for this much in one.
constexpr size_t kWgetMaxPostBytes = 100 * 1024;

/// Runs `program` with `args` as its argv (after argv[0]), with no shell, and
/// collects what it writes. `outStderr`, when set, gets stderr apart;
/// otherwise stderr goes to `outStdout` too. `stdinData`, when set, is piped
/// to its stdin. `whileRunning`, when set, is called about ten times a second
/// until the program ends; returning false stops it. `maxStdout`, when not 0,
/// stops it once it has written more than that to stdout. Returns the exit
/// code, kDidNotRun, kStopped or kTooLarge.
int RunProgram(const char* program, const std::vector<std::string>& args, const std::string* stdinData,
               std::string& outStdout, std::string* outStderr, const std::function<bool()>* whileRunning = nullptr,
               size_t maxStdout = 0)
{
    outStdout.clear();
    if (outStderr)
    {
        outStderr->clear();
    }

    int outPipe[2] = { -1, -1 };
    int errPipe[2] = { -1, -1 };
    int inPipe[2] = { -1, -1 };
    const auto closeBoth = [](int (&ends)[2])
    {
        for (int& end : ends)
        {
            if (end >= 0)
            {
                close(end);
                end = -1;
            }
        }
    };

    if (pipe(outPipe) != 0 || (outStderr && pipe(errPipe) != 0) || (stdinData && pipe(inPipe) != 0))
    {
        DEKI_LOG_ERROR("[deki-http] pipe() failed: %s", strerror(errno));
        closeBoth(outPipe);
        closeBoth(errPipe);
        closeBoth(inPipe);
        return kDidNotRun;
    }

    // argv; the pointers are into `args`, which outlives the call.
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(program));
    for (const auto& a : args)
    {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0)
    {
        DEKI_LOG_ERROR("[deki-http] fork() failed: %s", strerror(errno));
        closeBoth(outPipe);
        closeBoth(errPipe);
        closeBoth(inPipe);
        return kDidNotRun;
    }

    if (pid == 0)
    {
        // Child. Only async-signal-safe calls from here to execvp.
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(outStderr ? errPipe[1] : outPipe[1], STDERR_FILENO);
        close(outPipe[0]);
        close(outPipe[1]);
        if (outStderr)
        {
            close(errPipe[0]);
            close(errPipe[1]);
        }
        if (stdinData)
        {
            dup2(inPipe[0], STDIN_FILENO);
            close(inPipe[0]);
            close(inPipe[1]);
        }

        execvp(program, argv.data());
        _exit(kNotFound);  // exec failed: not installed or not on PATH
    }

    // Parent.
    close(outPipe[1]);
    if (outStderr)
    {
        close(errPipe[1]);
    }

    if (stdinData)
    {
        close(inPipe[0]);
        // The program can exit early (bad URL, timeout) with nobody reading
        // this pipe, and the default SIGPIPE would kill the editor instead of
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

    // Both outputs read as they come, so neither fills its pipe and blocks
    // the program while the other is waited on.
    char buffer[4096];
    bool stopped = false;
    bool tooLarge = false;
    bool outOpen = true;
    bool errOpen = outStderr != nullptr;
    while (outOpen || errOpen)
    {
        pollfd ready[2] = { { outOpen ? outPipe[0] : -1, POLLIN, 0 }, { errOpen ? errPipe[0] : -1, POLLIN, 0 } };
        const int polled = poll(ready, 2, whileRunning ? 100 : -1);
        if (whileRunning && !stopped && !(*whileRunning)())
        {
            // Asked to stop: end it, then read what is left until its end.
            kill(pid, SIGTERM);
            stopped = true;
        }
        if (polled == 0 || (polled < 0 && errno == EINTR))
        {
            continue;
        }
        if (polled < 0)
        {
            break;
        }
        for (int i = 0; i < 2; ++i)
        {
            if (ready[i].fd < 0 || !(ready[i].revents & (POLLIN | POLLHUP | POLLERR)))
            {
                continue;
            }
            const ssize_t n = read(ready[i].fd, buffer, sizeof(buffer));
            if (n > 0 && i == 0 && tooLarge)
            {
                // Past the limit: what is left is read and dropped, so the
                // program is not held up writing it while it ends.
            }
            else if (n > 0)
            {
                (i == 0 ? outStdout : *outStderr).append(buffer, static_cast<size_t>(n));
                if (i == 0 && maxStdout > 0 && outStdout.size() > maxStdout)
                {
                    kill(pid, SIGTERM);
                    tooLarge = true;
                    outStdout.clear();
                }
            }
            else if (n == 0 || errno != EINTR)
            {
                (i == 0 ? outOpen : errOpen) = false;
            }
        }
    }
    close(outPipe[0]);
    if (outStderr)
    {
        close(errPipe[0]);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
    if (tooLarge)
    {
        return kTooLarge;
    }
    if (stopped)
    {
        return kStopped;
    }
    if (!WIFEXITED(status))
    {
        DEKI_LOG_WARNING("[deki-http] %s ended abnormally", program);
        return kDidNotRun;
    }
    return WEXITSTATUS(status);
}

/// Splits curl's output into the body and the status code.
IDekiHttpClient::Response SplitStatus(const std::string& raw)
{
    IDekiHttpClient::Response r;

    const size_t marker = raw.rfind(kStatusMarker);
    if (marker == std::string::npos)
    {
        // No marker: curl produced nothing usable.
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

/// The status of the last response wget printed with --server-response: after
/// redirects, the one the body is from. -1 when there is none.
int WgetStatus(const std::string& serverResponse)
{
    // A status line, "  HTTP/1.1 404 Not Found", starts its line after the
    // indent; "HTTP/" anywhere else (a header's value) is not one.
    int status = -1;
    size_t line = 0;
    while (line < serverResponse.size())
    {
        size_t end = serverResponse.find('\n', line);
        if (end == std::string::npos)
        {
            end = serverResponse.size();
        }
        size_t at = line;
        while (at < end && serverResponse[at] == ' ')
        {
            ++at;
        }
        if (serverResponse.compare(at, 5, "HTTP/") == 0)
        {
            const size_t space = serverResponse.find(' ', at);
            if (space < end)
            {
                const int code = std::atoi(serverResponse.c_str() + space + 1);
                if (code >= 100 && code <= 599)
                {
                    status = code;
                }
            }
        }
        line = end + 1;
    }
    return status;
}

/// Logs a run that failed, once it is known which way.
void LogFailedRun(const char* program, int code, const std::string& output)
{
    if (code == kNotFound)
    {
        DEKI_LOG_ERROR("[deki-http] '%s' is not installed", program);
    }
    else if (code != kStopped && code != kDidNotRun)
    {
        DEKI_LOG_WARNING("[deki-http] %s exited %d: %s", program, code, output.c_str());
    }
}

/// Flags every curl request uses.
void AppendCurlArgs(std::vector<std::string>& args, const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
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

/// Flags every wget request uses: the server's response printed (to read the
/// status from), one try, redirects followed, `timeoutMs` for connecting and
/// for each wait for data.
void AppendWgetArgs(std::vector<std::string>& args, const IDekiHttpClient::HeaderList& headers, uint32_t timeoutMs)
{
    args.push_back("--server-response");
    args.push_back("--tries=1");
    args.push_back("--max-redirect=20");
    args.push_back("--timeout=" + std::to_string((timeoutMs + 999) / 1000));
    args.push_back("--no-config");  // no .wgetrc changes what is sent
    for (const auto& [name, value] : headers)
    {
        args.push_back("--header=" + name + ": " + value);
    }
}

/// The answer for a body over the limit a caller set.
IDekiHttpClient::Response TooLarge(const std::string& url, uint64_t maxBytes)
{
    DEKI_LOG_WARNING("[deki-http] %s is larger than %llu bytes; not read", url.c_str(),
                     static_cast<unsigned long long>(maxBytes));
    IDekiHttpClient::Response r;
    r.error = kTooLargeError;
    return r;
}

/// Runs a wget request whose body comes back on stdout, stopped once the
/// body is past `maxBytes` (0: no limit).
IDekiHttpClient::Response RunWget(std::vector<std::string>& args, const std::string& url, uint64_t maxBytes = 0)
{
    args.push_back("--output-document=-");
    args.push_back("--content-on-error");  // the body of a 404 too, as curl gives it
    args.push_back("--");
    args.push_back(url);

    std::string body;
    std::string serverResponse;
    const int code = RunProgram("wget", args, nullptr, body, &serverResponse, nullptr, static_cast<size_t>(maxBytes));
    if (code == kTooLarge)
    {
        return TooLarge(url, maxBytes);
    }
    if (code != 0 && code != kWgetServerError)
    {
        LogFailedRun("wget", code, serverResponse);
        return {};
    }
    IDekiHttpClient::Response r;
    r.status = WgetStatus(serverResponse);
    r.body = r.status > 0 ? body : std::string();
    return r;
}

}  // namespace

CurlHttpClient::Tool CurlHttpClient::Program() const
{
    if (m_Tool != Tool::Auto)
    {
        return m_Tool;
    }
    // Looked for once: curl if it runs, else wget.
    static std::atomic<int> found{ 0 };
    int tool = found.load();
    if (tool == 0)
    {
        std::string out;
        if (RunProgram("curl", { "--version" }, nullptr, out, nullptr) == 0)
        {
            tool = static_cast<int>(Tool::Curl);
        }
        else if (RunProgram("wget", { "--version" }, nullptr, out, nullptr) == 0)
        {
            DEKI_LOG_INFO("[deki-http] curl is not installed; using wget");
            tool = static_cast<int>(Tool::Wget);
        }
        else
        {
            DEKI_LOG_ERROR("[deki-http] neither curl nor wget is installed: install one to enable HTTP here");
            tool = static_cast<int>(Tool::Curl);  // fails visibly on each request
        }
        found = tool;
    }
    return static_cast<Tool>(tool);
}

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
    return GetAtMost(url, 0, headers, timeoutMs);
}

IDekiHttpClient::Response CurlHttpClient::GetAtMost(const std::string& url, uint64_t maxBytes,
                                                    const HeaderList& headers, uint32_t timeoutMs)
{
    std::vector<std::string> args;
    if (Program() == Tool::Wget)
    {
        AppendWgetArgs(args, headers, timeoutMs);
        Response r = RunWget(args, url, maxBytes);
        return maxBytes > 0 && r.body.size() > maxBytes ? TooLarge(url, maxBytes) : r;
    }

    AppendCurlArgs(args, headers, timeoutMs);
    if (maxBytes > 0)
    {
        // curl stops at a length the server announces past it; a body with no
        // length is counted below as it comes.
        args.push_back("--max-filesize");
        args.push_back(std::to_string(maxBytes));
    }
    args.push_back("--");  // no more flags; a URL starting with '-' is still a URL
    args.push_back(url);

    // The body, then the status curl writes after it.
    const size_t maxOutput = maxBytes > 0 ? static_cast<size_t>(maxBytes) + std::strlen(kStatusMarker) + 3 : 0;
    std::string raw;
    const int code = RunProgram("curl", args, nullptr, raw, nullptr, nullptr, maxOutput);
    if (code == kTooLarge || code == kCurlTooLarge)
    {
        return TooLarge(url, maxBytes);
    }
    if (code != 0)
    {
        LogFailedRun("curl", code, raw);
        return {};  // status -1, empty body
    }
    Response r = SplitStatus(raw);
    return maxBytes > 0 && r.body.size() > maxBytes ? TooLarge(url, maxBytes) : r;
}

IDekiHttpClient::Response CurlHttpClient::PostJson(const std::string& url, const std::string& body,
                                                   const HeaderList& headers, uint32_t timeoutMs)
{
    std::vector<std::string> args;
    if (Program() == Tool::Wget)
    {
        // wget takes the body as an argument, which has room for this much.
        if (body.size() > kWgetMaxPostBytes)
        {
            DEKI_LOG_WARNING("[deki-http] a %zu byte POST is more than wget can send", body.size());
            return {};
        }
        AppendWgetArgs(args, headers, timeoutMs);
        args.push_back("--header=Content-Type: application/json");
        args.push_back("--post-data=" + body);
        return RunWget(args, url);
    }

    AppendCurlArgs(args, headers, timeoutMs);
    args.push_back("-H");
    args.push_back("Content-Type: application/json");
    args.push_back("-X");
    args.push_back("POST");
    args.push_back("--data-binary");
    args.push_back("@-");  // read the body from stdin, so it needs no escaping
    args.push_back("--");
    args.push_back(url);

    std::string raw;
    const int code = RunProgram("curl", args, &body, raw, nullptr);
    if (code != 0)
    {
        LogFailedRun("curl", code, raw);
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
    const bool wget = Program() == Tool::Wget;

    std::vector<std::string> args;
    if (wget)
    {
        // No data for that long is a stall.
        AppendWgetArgs(args, options.headers, options.stallTimeoutMs);
        args.push_back("--output-document=" + part);
        args.push_back("--");
        args.push_back(url);
    }
    else
    {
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
    }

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

    std::string out;
    std::string serverResponse;
    const int code = RunProgram(wget ? "wget" : "curl", args, nullptr, out, wget ? &serverResponse : nullptr, &watch);
    const bool ran = code == 0 || (wget && code == kWgetServerError);
    if (!ran)
    {
        LogFailedRun(wget ? "wget" : "curl", code, wget ? serverResponse : out);
    }
    const int status = !ran ? -1 : wget ? WgetStatus(serverResponse) : SplitStatus(out).status;
    const uint64_t received = sizeOfPart();
    if (!ran || status < 200 || status > 299 || (options.maxBytes > 0 && received > options.maxBytes))
    {
        if (tooLarge)
        {
            DEKI_LOG_WARNING("[deki-http] %s is larger than %llu bytes; not kept", url.c_str(),
                             static_cast<unsigned long long>(options.maxBytes));
        }
        unlink(part.c_str());
        return status;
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
    return status;
}

#else  // _WIN32, ESP32 or ESP-IDF

// Those platforms have their own client; here this file has only stubs, so
// the package keeps one source list on every platform.

CurlHttpClient::Tool CurlHttpClient::Program() const
{
    return m_Tool;
}

std::string CurlHttpClient::FetchUrl(const std::string& /*url*/)
{
    DEKI_LOG_ERROR("[deki-http] CurlHttpClient is not used on this platform");
    return "";
}

IDekiHttpClient::Response CurlHttpClient::Get(const std::string&, const HeaderList&, uint32_t)
{
    return {};
}

IDekiHttpClient::Response CurlHttpClient::GetAtMost(const std::string&, uint64_t, const HeaderList&, uint32_t)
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
