#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct HttpResult {
  int status = 0;  // 0 when nothing came back
  std::string body, error;
  bool ok() const { return status >= 200 && status < 300; }
};

// Headers to send, as name and value.
using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

// How a browser asks for a URL: a page's script with fetch(), or the page itself (typed in, or followed from a link).
enum class BrowserRequest { Fetch, Page };

// The headers of a current Chrome on Windows asking for `url` (user agent, client hints, language, the Sec-Fetch-* of `kind`), for the
// adapters whose providers turn scripts away; each adapter names this itself, no other source is disguised. Sec-Fetch-Site follows
// from the page that asks, `own`'s Referer, and `url`: without a Referer a fetch is the URL's own page's and a page is typed in. A
// cross-origin fetch carries that page's Origin. `own` is added to them: a header of the same name (any case) replaces the
// browser's, and one with an empty value is not sent.
HttpHeaders browserHeaders(const std::string & url, const HttpHeaders & own = {}, BrowserRequest kind = BrowserRequest::Fetch);

// The bytes of answers received through every real Http since the program started (bodies, as they arrive, failed or cancelled
// answers too; not headers or what is sent). A fake counts nothing. Any thread may read it: the browser's download meter does.
uint64_t httpBytesDownloaded();

// A blocking GET, so a source can be tested with canned responses. The real one is httpclient's: WinHTTP on Windows,
// libcurl elsewhere.
class Http {
 public:
  virtual ~Http() = default;
  virtual HttpResult get(const std::string & url, const HttpHeaders & headers = {}) = 0;
  // Like get(), but stop before buffering more than max_bytes. An oversized
  // response keeps its HTTP status and returns no body. Fakes can supply it whole.
  virtual HttpResult getLimited(const std::string & url, const HttpHeaders & headers, size_t max_bytes) {
    auto result = get(url, headers);
    if (result.body.size() > max_bytes) {
      result.body.clear();
      result.error = "response too large";
    }
    return result;
  }
  // A blocking POST of a form (`body` is already form-encoded; the content type is application/x-www-form-urlencoded). The answer's body
  // is whatever bytes came, a zip included. An Http that does not post says so in the error, so the sources that only read still use fakes
  // that only get.
  virtual HttpResult post(const std::string & /*url*/, const std::string & /*body*/, const HttpHeaders & /*headers*/ = {}) {
    HttpResult r;
    r.error = "this Http does not post";
    return r;
  }
  // A blocking GET whose body is not waited for: it is given to `onChunk` in the pieces it arrives in (for a server-sent-events stream, which
  // has no end), and the call returns when the answer ends, when `onChunk` says false (stop), or when the Http is cancelled (within a second:
  // httpclient asks a few times a second), with the status and the error but no body. `onOpen` is told the status once, when the first bytes
  // of the answer come: only an answer with a 2xx status is given to `onChunk` (any other is the result's status and error). It is called
  // on the calling thread, and `cancel()` may be called from another. There is no time limit on the whole answer, only on silence
  // (`silenceSeconds`, 0 for none). The default reads the whole answer with `get()` and gives it as one chunk: what a test's fake does.
  virtual HttpResult stream(const std::string & url, const HttpHeaders & headers, const std::function<void(int)> & onOpen,
                            const std::function<bool(std::string_view)> & onChunk, int silenceSeconds = 60);
  // For a thread that is to stop: the request in progress ends soon (httpclient asks a few times a second) and every later
  // one at once, with no answer (status 0). Any thread may call it.
  void cancel() { cancelled_ = true; }
  bool cancelled() const { return cancelled_; }

 private:
  std::atomic<bool> cancelled_{false};
};

std::unique_ptr<Http> makeHttp();
