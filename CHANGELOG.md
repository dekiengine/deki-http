# Changelog

Notable changes to `deki-http`. Engine and editor changes are in the
[engine changelog](https://github.com/dekiengine/deki-engine/blob/master/CHANGELOG.md).

A package's `minEngine` names the engine version it needs. Before 1.0 a
breaking change bumps the minor across the editor, the engine and every
package together, so a package with no changes of its own is still released
alongside one that has them.

## Unreleased

### Added
- **A size limit for `Get`.** `DekiHttp::GetAtMost(url, maxBytes)` (and
  `IDekiHttpClient::GetAtMost`) refuses a body larger than `maxBytes` while
  it arrives, instead of holding all of it first: status -1, no body, and
  `error` says it was too large. curl is given `--max-filesize` and its
  output is counted as it comes, so a body with no length is stopped too;
  wget's output is counted the same way; WinHTTP stops reading at the limit
  or at a longer announced length. 0 is no limit, the same as `Get`. A client
  that does not override it (ESP-IDF's) calls `Get` and measures after.

### Changed
- Code moved off C idioms, with no change in behaviour: `[[maybe_unused]]` in
  place of `(void)x`, `()` in place of `(void)` in parameter lists.

## 0.50.0

### Added
- **Downloads to a file.** `DekiHttp::Download(url, path, options)` writes
  the body to disk as it arrives, never holding it in memory, with progress,
  cancel, a size limit (`maxBytes`) and a stall timeout instead of a fixed
  one. The file appears only when the whole of a 2xx answer arrived; on
  anything else the old file is left as it was. Both clients have it;
  `CanDownload()` says whether a client does.
- **wget where curl is missing.** On Linux the client runs wget when curl
  is not installed, as on the stock firmware of Anbernic's handhelds, with
  the same results: status codes, request headers, redirects, timeouts, JSON
  POST (up to 100 KB) and downloads with progress, a size limit and cancel.
  `CurlHttpClient(Tool::Wget)` asks for it by name.

### Changed
- `minEngine` 0.50.0: uses what is new in engine 0.50.0, so an older editor keeps
  this package's previous version.

## 0.40.0

### Changed
- `minEngine` 0.40.0: built against engine 0.40.0. A build of this package
  from before does not load and is rebuilt.

## 0.22.0

### Changed
- `minEngine` 0.22.0: built against engine 0.22.0. A build of this package
  from before does not load and is rebuilt.

## 0.20.0

### Fixed
- The component display names the translation check had missed are translated into Japanese, Simplified Chinese and Korean.

## 0.19.0

### Changed
- `minEngine` 0.19.0: built against engine 0.19.0, whose component metadata records the package each class is in. A build of this package from before does not load and is rebuilt.

### Added
- Japanese, Simplified Chinese and Korean: `editor/lang/ja.json`, `zh.json`
  and `ko.json` translate the names, tooltips and enum values this
  package's components show in the Inspector.

## 0.18.0

### Changed
- `minEngine` 0.18.0. Reflection ABI 21: the package must be rebuilt.
- **Names follow the code style** (deki-engine/docs/codestyle): types, functions and enum values are PascalCase, constants kPascalCase, members m_PascalCase, locals and parameters camelCase. The code is formatted with clang-format 22.
- The functions the editor finds by name are PascalCase: DekiHttpRegisterComponents, DekiHttpGetAutoComponentCount, DekiHttpEnsureRegistered and the rest. Built against engine ABI 21; a build of this package from before does not load and is rebuilt.

### Removed
- The former names from before 0.16.0 (bare class names, and deki-gpio's
  `DekiEsp32::ESP32PinSetup`). A scene that old is upgraded with 0.17 first.

## 0.17.0

### Changed
- `minEngine` 0.17.0. Reflection ABI 20: the package must be rebuilt.

## 0.16.0

### Changed
- **Moved into the `DekiHttp` namespace.** Every component was declared at global
  scope, which made its identity a bare class name — the name a scene file
  stores and the name the registry keys on — so two packages defining one name
  collided there with nothing to tell them apart. Each component carries
  `DEKI_FORMER_NAME` with the name it was saved under before, so existing
  scenes load unchanged and are written back qualified on the next save.
  Code naming these types needs the namespace: `using namespace DekiHttp;` or a
  qualified name.
- Enum properties are stored by name rather than by number, so appending to an
  enum or reordering one no longer changes what a saved scene means. Files
  written before this still read.
- `minEngine` 0.16.0. Reflection ABI 17: the package must be rebuilt.

## 0.15.0

### Changed
- No changes of its own. Released alongside engine 0.15.0 so `minEngine`
  tracks the engine version.
