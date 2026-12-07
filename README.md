# deki-http

Docs: https://dekiengine.github.io/deki-http/ (components and properties, generated from the code)

Provides an `IDekiHttpClient` implementation for computers and Linux handhelds, registered into `DekiHttp` by a SetupComponent. In the editor it runs by itself when the editor finishes loading packages; a built game lists it in its boot scene's `setupComponents` (`DekiHttp::WinHttpClientComponent` and `DekiHttp::CurlHttpClientComponent`, each of which does nothing off its own system).

Other packages consume HTTP via the one-call facade:

```cpp
std::string body = DekiHttp::FetchUrl("http://example.com/api");
// returns "" if no client is registered or the fetch failed
```

An answer from a server not trusted to keep it small is read with a limit,
and stopped once past it rather than held whole first:

```cpp
const auto r = DekiHttp::GetAtMost(url, 512 * 1024);
// larger: r.status is -1 and r.error says so. 0 is no limit, as Get().
```

A large file goes straight to disk, never whole in memory:

```cpp
DekiHttp::HttpDownloadOptions options;
options.maxBytes = expectedSize;                       // refuse anything larger
options.progress = [](uint64_t got, uint64_t total) {};  // on the downloading thread
options.cancel = &stopFlag;                            // std::atomic<bool>, set from anywhere
const int status = DekiHttp::Download(url, "downloads/game.zip", options);  // a real path, not F:/ or S:/
// 200: the file is there. Anything else: the old file (if any) is as it was.
```

The body goes to `<path>.part` and is renamed only when the whole of a 2xx
answer arrived. A download stops when nothing arrives for `stallTimeoutMs`,
not after a fixed time, so a big file on a slow link still finishes.

## Implementations

- `WinHttpClient` (Windows): WinHTTP. Linked via `winhttp.lib` (declared in `package.cmake` as `PACKAGE_SYSTEM_LIBS`).
- `CurlHttpClient` (Linux, macOS, Linux handhelds): runs the `curl` program, so the device needs curl and its certificates.

## Embedded targets

Boards with ESP-IDF have their own client in their integration package.

## Namespace

Types live in `DekiHttp`. Scene files store the qualified name, and so does code:

```cpp
using namespace DekiHttp;
obj->AddComponent<SomeComponent>();
```

## Community

Questions, ideas and what you made with Deki: [the Deki Discord](https://dekiengine.com/discord/).
