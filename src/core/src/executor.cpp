#include "zalie/executor.hpp"

#include <aeronet/aeronet-client.hpp>
#include <aeronet/http-constants.hpp>
#include <aeronet/string-equal-ignore-case.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

#ifdef ZALIE_ENABLE_JS
#include <aeronet/html-element.hpp>
#include <aeronet/web-client-config.hpp>
#include <aeronet/web-client.hpp>
#include <aeronet/web-page.hpp>
#include <condition_variable>
#include <deque>
#include <span>
#include <string>

#include "large-stack-thread.hpp"
#endif

#include "http-client-setup.hpp"
#include "zalie/exchange.hpp"
#include "zalie/method.hpp"
#include "zalie/raw-chars.hpp"
#include "zalie/request.hpp"
#include "zalie/resolved-request.hpp"
#include "zalie/string-pool.hpp"

namespace zalie {

namespace {

using std::chrono::steady_clock;

std::unique_ptr<aeronet::HttpClient> NewClient(aeronet::HttpClientConfig config,
                                               std::type_identity<aeronet::HttpClient> /*type*/) {
  return std::make_unique<aeronet::HttpClient>(std::move(config));
}

#ifdef ZALIE_ENABLE_JS
std::unique_ptr<aeronet::WebClient> NewClient(aeronet::HttpClientConfig config,
                                              std::type_identity<aeronet::WebClient> /*type*/) {
  // The bytecode of the scripts of the pages, compiled once: bounded lower than the default of aeronet (64 MiB).
  static constexpr std::size_t kScriptCacheBytes = 16UL << 20U;
  aeronet::WebClientConfig webConfig;
  webConfig.http = std::move(config);
  webConfig.maxScriptCacheBytes = kScriptCacheBytes;
  return std::make_unique<aeronet::WebClient>(std::move(webConfig));
}
#endif

// The clients of one thread (HttpClient, or WebClient for the page loads), by settings. A handful at most: a linear
// scan is the fastest lookup.
template <class Client>
class ClientCache {
 public:
  explicit ClientCache(std::size_t maxBodyBytes) noexcept : _maxBodyBytes(maxBodyBytes) {}

  Client& get(const RequestSettings& settings) {
    const ClientKey key = KeyOf(settings);
    for (Entry& entry : _entries) {
      if (entry.key == key) {
        return *entry.client;
      }
    }
    static constexpr std::size_t kMaxClients = 8;
    if (_entries.size() == kMaxClients) {
      _entries.erase(_entries.begin());  // least recently created
    }
    _entries.emplace_back(key, NewClient(MakeConfig(key, _maxBodyBytes), std::type_identity<Client>{}));
    return *_entries.back().client;
  }

 private:
  struct Entry {
    ClientKey key;
    std::unique_ptr<Client> client;
  };

  amc::vector<Entry> _entries;
  std::size_t _maxBodyBytes;
};

// The size of a decoded body as received, given by the client in the header 'value': 0 when it is not a number.
std::size_t ParseEncodedBytes(std::string_view value) noexcept {
  std::size_t bytes = 0;
  const char* pEnd = value.data() + value.size();
  const auto [ptr, errc] = std::from_chars(value.data(), pEnd, bytes);
  return errc == std::errc{} && ptr == pEnd ? bytes : 0;
}

// Copies the status line and headers of 'head' into the string pool of the response, in one allocation.
// The client consumes Content-Type and Content-Length while parsing (they describe the body it hands over), so they are
// given back by 'info' for a streamed body. aeronet servers send no reason phrase: the standard one is shown instead.
// The client replaces the Content-Encoding of a body it decodes by headers of its own (the coding, the size as
// received): the headers show the Content-Encoding sent by the server, originalEncoding and encodedBytes the decoding.
void CopyHead(const aeronet::HttpResponse& head, const aeronet::ResponseBodyInfo* pInfo, Response& response) {
  static constexpr std::string_view kOriginalEncoding = aeronet::http::OriginalEncodingHeaderName;
  static constexpr std::string_view kOriginalEncodedLength = aeronet::http::OriginalEncodedLengthHeaderName;
  StringPool strings(head.headSize() + head.reason().size() + (pInfo == nullptr ? 0 : pInfo->contentType.size()) + 64);
  response.status = head.status();
  const std::string_view reason = head.reason();
  response.reason = strings.store(reason.empty() ? aeronet::http::ReasonPhraseFor(head.status()) : reason);
  response.headers.clear();
  for (const auto& [name, value] : head.headers()) {
    if (name == kOriginalEncoding) {
      const std::string_view encoding = strings.store(value);
      response.headers.push_back({std::string_view(aeronet::http::ContentEncoding), encoding});
      if (!aeronet::CaseInsensitiveEqual(encoding, aeronet::http::identity)) {
        response.originalEncoding = encoding;
      }
    } else if (name == kOriginalEncodedLength) {
      response.encodedBytes = ParseEncodedBytes(value);
    } else {
      response.headers.push_back({strings.store(name), strings.store(value)});
    }
  }
  if (pInfo != nullptr) {
    if (!pInfo->contentType.empty()) {
      response.headers.push_back({"content-type", strings.store(pInfo->contentType)});
    }
    if (pInfo->sizeKnown()) {
      RawChars32 length;
      AppendAll(length, pInfo->size);
      response.headers.push_back({"content-length", strings.store(length)});
    }
  } else if (const std::string_view contentType = head.headerValueOrEmpty("content-type");
             !contentType.empty() && !HasHeader(response.headers, "content-type")) {
    response.headers.push_back({"content-type", strings.store(contentType)});
  }
  response.headBytes = head.headSize();
  // Keep the strings stored earlier (warnings) alive: splice the new pool into the response one.
  response.strings.splice(strings);
}

// Collects the body of the final response, follows the progress and cancels the transfer when asked.
class CollectingSink final : public aeronet::ResponseBodySink {
 public:
  CollectingSink(Response& response, Progress& progress, steady_clock::time_point start, std::size_t maxBodyBytes)
      : _response(response), _progress(progress), _start(start), _maxBodyBytes(maxBodyBytes) {}

  bool onHead(const aeronet::HttpResponse& head, const aeronet::ResponseBodyInfo& info) override {
    if (_progress.cancelRequested.load(std::memory_order_relaxed)) {
      return false;
    }
    _response.timings.head = steady_clock::now() - _start;
    CopyHead(head, &info, _response);
    _headCopied = true;
    if (info.sizeKnown()) {
      _response.body.raw.reserve(std::min(info.size, _maxBodyBytes));  // the only allocation of the body
      _progress.expectedBytes.store(info.size, std::memory_order_relaxed);
    }
    _progress.headReceived.store(true, std::memory_order_release);
    return true;
  }

  bool onBody(std::string_view chunk) override {
    if (_progress.cancelRequested.load(std::memory_order_relaxed)) {
      return false;
    }
    if (_response.body.raw.size() + chunk.size() > _maxBodyBytes) {
      _tooLarge = true;
      return false;
    }
    _response.body.raw.append(chunk);
    _progress.bytesReceived.fetch_add(chunk.size(), std::memory_order_relaxed);
    return true;
  }

  [[nodiscard]] bool headCopied() const noexcept { return _headCopied; }
  [[nodiscard]] bool tooLarge() const noexcept { return _tooLarge; }

 private:
  Response& _response;
  Progress& _progress;
  steady_clock::time_point _start;
  std::size_t _maxBodyBytes;
  bool _headCopied{false};
  bool _tooLarge{false};
};

std::string_view ErrorMessage(aeronet::HttpClientErrc errc, const ResolvedRequest& request, Response& response) {
  switch (errc) {
    case aeronet::HttpClientErrc::connectFailed:
      return "Could not connect: unknown host, connection refused or connect timeout.";
    case aeronet::HttpClientErrc::tlsError:
      return request.settings.verifyTls
                 ? "TLS handshake failed. For a self-signed certificate, disable 'Verify TLS certificate' in the "
                   "request settings."
                 : "TLS handshake failed.";
    case aeronet::HttpClientErrc::timeout: {
      RawChars32 message;
      AppendAll(message, "No complete response within ", request.settings.timeoutMs,
                " ms (timeout of the request settings).");
      return response.strings.store(message);
    }
    case aeronet::HttpClientErrc::invalidUrl:
      return "Invalid URL: only absolute http:// and https:// URLs are supported (no user:password@ part).";
    default:
      return response.strings.concat({aeronet::ErrcToStr(errc), "."});
  }
}

// Starts an exchange: false if it was cancelled before.
bool Start(Response& response, const Progress& progress) {
  response.timings.startedAt = std::chrono::system_clock::now();
  if (progress.cancelRequested.load(std::memory_order_relaxed)) {
    response.state = ExchangeState::cancelled;
    response.error = "Cancelled before being sent.";
    return false;
  }
  return true;
}

// Runs 'fn': an exception it throws fails the exchange, with its message.
template <class Fn>
void RunGuarded(Response& response, steady_clock::time_point start, Fn&& fn) {
  try {
    std::forward<Fn>(fn)();
  } catch (const std::exception& ex) {
    response.timings.total = steady_clock::now() - start;
    response.state = ExchangeState::failed;
    response.error = response.strings.store(ex.what());
  }
}

// Why the scripts of a request were not run.
constexpr std::string_view kScriptsNotRun =
    Executor::kPageLoads
        ? "The scripts of a page run for GET requests only: sent as a plain request."
        : "This build of Zalie cannot run the scripts of a page (ZALIE_ENABLE_JS): sent as a plain request.";

void Execute(ClientCache<aeronet::HttpClient>& clients, Exchange& exchange, Progress& progress,
             std::size_t maxBodyBytes) {
  const ResolvedRequest& request = exchange.request;
  Response& response = exchange.response;
  const steady_clock::time_point start = steady_clock::now();
  if (!Start(response, progress)) {
    return;
  }
  if (request.settings.runScripts) {
    response.warnings.push_back(kScriptsNotRun);
  }
  CollectingSink sink(response, progress, start, maxBodyBytes);
  RunGuarded(response, start, [&] {
    aeronet::HttpClient& client = clients.get(request.settings);
    aeronet::HttpRequest req = client.makeRequest(ToAeronet(request.method), request.url);
    AddHeaders(request, req, [&response](std::string_view reason, std::string_view name) {
      response.warnings.push_back(response.strings.concat({reason, name}));
    });
    if (!request.body.empty()) {
      const std::string_view contentType = request.headerValue("content-type");
      // The body stays owned by the exchange, alive for the whole call: no copy.
      req.bodyStatic(std::string_view(request.body), contentType.empty() ? "text/plain" : contentType);
    }
    aeronet::HttpClientResult result = client.request(std::move(req), sink);
    response.timings.total = steady_clock::now() - start;
    if (result) {
      if (!sink.headCopied()) {
        CopyHead(*result, nullptr, response);
      } else if (response.encodedBytes == 0) {
        // A body decoded as it arrived: its size as received is only known at its end, from the final head.
        response.encodedBytes =
            ParseEncodedBytes(result->headerValueOrEmpty(aeronet::http::OriginalEncodedLengthHeaderName));
      }
      response.state = ExchangeState::completed;
    } else if (progress.cancelRequested.load(std::memory_order_relaxed)) {
      response.state = ExchangeState::cancelled;
      response.error = "Cancelled.";
    } else if (sink.tooLarge()) {
      response.state = ExchangeState::failed;
      response.error = "Response body too large: it was cut (see the maximum body size in the settings).";
    } else {
      response.state = ExchangeState::failed;
      response.error = ErrorMessage(result.error(), request, response);
    }
  });
  response.body.analyze(response.headerValue("content-type"));
}

#ifdef ZALIE_ENABLE_JS

// Whether a request is loaded as a web page, by the page loader of the executor.
bool IsPageLoad(const ResolvedRequest& request) noexcept {
  return request.settings.runScripts && request.method == Method::get;
}

std::string_view PageErrorMessage(aeronet::WebErrc errc) noexcept {
  // By aeronet::WebErrc, then for an error that a later version of aeronet would add.
  static constexpr std::array<std::string_view, 5> kMessages{
      "Invalid URL for a page: only absolute http:// and https:// URLs are supported (no user:password@ part).",
      "Could not load the page: the request of the document failed (unknown host, connection refused, TLS or "
      "timeout).",
      "The scripts of the page started too many navigations.",
      "Blocked: a page of the Internet cannot lead to this machine nor to its local network.",
      "The page could not be loaded."};
  static_assert(static_cast<std::size_t>(aeronet::WebErrc::invalidUrl) == 0 &&
                static_cast<std::size_t>(aeronet::WebErrc::requestFailed) == 1 &&
                static_cast<std::size_t>(aeronet::WebErrc::tooManyNavigations) == 2 &&
                static_cast<std::size_t>(aeronet::WebErrc::addressBlocked) == 3);
  return kMessages[std::min(static_cast<std::size_t>(errc), kMessages.size() - 1)];
}

// Copies the DOM of a loaded page into the response, with what its scripts reported.
void ReadPage(aeronet::WebPage& page, Response& response, std::size_t maxBodyBytes) {
  response.status = page.status();
  response.reason = aeronet::http::ReasonPhraseFor(page.status());
  response.pageUrl = response.strings.store(page.url());
  response.state = ExchangeState::completed;
  if (const aeronet::HtmlElement root = page.document().documentElement()) {
    std::string html;
    root.appendOuterHtml(html);
    if (html.size() > maxBodyBytes) {
      html.resize(maxBodyBytes);
      response.state = ExchangeState::failed;
      response.error = "Page too large: it was cut (see the maximum body size in the settings).";
    }
    response.body.raw.assign(std::string_view(html));
  }
  // The first line of the first errors ("TypeError: x is undefined"), their stacks left out.
  static constexpr std::size_t kMaxErrors = 3;
  static constexpr std::size_t kMaxErrorBytes = 300;
  const std::span<const std::string_view> errors = page.uncaughtErrors();
  for (std::string_view error : errors.first(std::min(errors.size(), kMaxErrors))) {
    error = error.substr(0, std::min(error.find('\n'), kMaxErrorBytes));
    response.warnings.push_back(response.strings.concat({"Script error: ", error}));
  }
  if (errors.size() > kMaxErrors) {
    RawChars32 more;
    AppendAll(more, "And ", errors.size() - kMaxErrors, " more script errors.");
    response.warnings.push_back(response.strings.store(more));
  }
  if (page.stopReason() == aeronet::StopReason::TimedOut) {
    response.warnings.push_back("The page was still loading at the timeout: its DOM is shown as it was then.");
  }
}

void LoadPage(ClientCache<aeronet::WebClient>& clients, Exchange& exchange, Progress& progress,
              std::size_t maxBodyBytes) {
  const ResolvedRequest& request = exchange.request;
  Response& response = exchange.response;
  const steady_clock::time_point start = steady_clock::now();
  if (!Start(response, progress)) {
    return;
  }
  if (!request.headers.empty() || !request.body.empty()) {
    response.warnings.push_back(
        "A page load sends the URL only: the headers and the body of the request are not sent.");
  }
  RunGuarded(response, start, [&] {
    aeronet::WebClient& web = clients.get(request.settings);
    auto page = web.navigate(request.url, {.untilSelector = {},
                                           .until = aeronet::LoadState::Load,
                                           .timeout = std::chrono::milliseconds{KeyOf(request.settings).timeoutMs}});
    response.timings.total = steady_clock::now() - start;
    response.timings.head = response.timings.total;
    if (progress.cancelRequested.load(std::memory_order_relaxed)) {
      response.state = ExchangeState::cancelled;
      response.error = "Cancelled.";
    } else if (!page) {
      response.state = ExchangeState::failed;
      response.error = PageErrorMessage(page.error());
    } else {
      ReadPage(*page, response, maxBodyBytes);
      progress.bytesReceived.store(response.body.raw.size(), std::memory_order_relaxed);
    }
  });
  response.body.analyze(response.contentType(), response.pageLoad());
}

#endif

}  // namespace

#ifdef ZALIE_ENABLE_JS

// Loads the pages one at a time, on a thread whose stack leaves room to the scripts
// (WebClientConfig::maxScriptStackSize is 1 MiB). Its WebClients live as long as it: their cookies too.
class Executor::PageLoader {
 public:
  explicit PageLoader(Executor& executor) : _executor(executor), _thread(kStackBytes, &PageLoader::Run, this) {}

  PageLoader(const PageLoader&) = delete;
  PageLoader& operator=(const PageLoader&) = delete;
  PageLoader(PageLoader&&) = delete;
  PageLoader& operator=(PageLoader&&) = delete;

  // Stops after the page in progress, if any: the queued ones are dropped.
  ~PageLoader() {
    {
      std::scoped_lock lock(_mutex);
      _stop = true;
    }
    _condition.notify_one();
    _thread.join();
  }

  void push(Job job) {
    {
      std::scoped_lock lock(_mutex);
      _jobs.push_back(std::move(job));
    }
    _condition.notify_one();
  }

 private:
  static constexpr std::size_t kStackBytes = 8UL << 20U;

  static void Run(void* pLoader) { static_cast<PageLoader*>(pLoader)->loop(); }

  void loop() {
    const std::size_t maxBodyBytes = _executor._options.maxBodyBytes;
    ClientCache<aeronet::WebClient> clients(maxBodyBytes);  // created, used and destroyed by this thread only
    for (Job job; next(job);) {
      Exchange exchange{
          .request = std::move(job.request), .response = {}, .ticket = job.ticket, .requestId = job.requestId};
      LoadPage(clients, exchange, *job.progress, maxBodyBytes);
      _executor.complete(std::move(exchange));
    }
  }

  // Waits for the next page to load: false when stopped.
  bool next(Job& job) {
    std::unique_lock lock(_mutex);
    _condition.wait(lock, [this] { return _stop || !_jobs.empty(); });
    if (_stop) {
      return false;
    }
    job = std::move(_jobs.front());
    _jobs.pop_front();
    return true;
  }

  Executor& _executor;
  std::mutex _mutex;
  std::condition_variable _condition;
  std::deque<Job> _jobs;
  bool _stop{false};
  LargeStackThread _thread;  // last: it starts once the members above exist
};

#else

class Executor::PageLoader {};

#endif

Executor::Executor(Options options) : _options(options) {
  const std::uint32_t nbWorkers = std::max(options.nbWorkers, 1U);
  _workers.reserve(nbWorkers);
  for (std::uint32_t i = 0; i < nbWorkers; ++i) {
    _workers.emplace_back([this](const std::stop_token& stopToken) { workerLoop(stopToken); });
  }
}

Executor::~Executor() {
  {
    std::scoped_lock lock(_jobsMutex);
    for (Job& job : _jobs) {
      job.progress->cancelRequested.store(true, std::memory_order_relaxed);
    }
  }
  for (std::jthread& worker : _workers) {
    worker.request_stop();
  }
  _jobsCondition.notify_all();
  _workers.clear();  // joins
  _pPageLoader.reset();
}

Executor::Ticket Executor::submit(ResolvedRequest request, std::uint64_t requestId) {
  Ticket ticket{.progress = std::make_shared<Progress>(), .id = _nextTicket.fetch_add(1, std::memory_order_relaxed)};
  ticket.progress->startedAt = steady_clock::now();
  _pending.fetch_add(1, std::memory_order_relaxed);
  Job job{.request = std::move(request), .progress = ticket.progress, .ticket = ticket.id, .requestId = requestId};
#ifdef ZALIE_ENABLE_JS
  if (IsPageLoad(job.request)) {
    std::scoped_lock lock(_jobsMutex);
    if (!_pPageLoader) {
      _pPageLoader = std::make_unique<PageLoader>(*this);
    }
    _pPageLoader->push(std::move(job));
    return ticket;
  }
#endif
  {
    std::scoped_lock lock(_jobsMutex);
    _jobs.push_back(std::move(job));
  }
  _jobsCondition.notify_one();
  return ticket;
}

void Executor::Cancel(const Ticket& ticket) noexcept {
  if (ticket.progress) {
    ticket.progress->cancelRequested.store(true, std::memory_order_relaxed);
  }
}

std::size_t Executor::poll(amc::vector<Exchange>& out) {
  std::scoped_lock lock(_completedMutex);
  const std::size_t count = _completed.size();
  for (Exchange& exchange : _completed) {
    out.push_back(std::move(exchange));
  }
  _completed.clear();
  _pending.fetch_sub(count, std::memory_order_relaxed);
  return count;
}

bool Executor::waitForCompletion(std::chrono::milliseconds timeout) {
  std::unique_lock lock(_completedMutex);
  return _completedCondition.wait_for(lock, timeout, [this] { return !_completed.empty(); });
}

void Executor::complete(Exchange exchange) {
  {
    std::scoped_lock lock(_completedMutex);
    _completed.push_back(std::move(exchange));
  }
  _completedCondition.notify_all();
  if (_options.wakeFn != nullptr) {
    _options.wakeFn(_options.pWakeUserData);
  }
}

void Executor::workerLoop(const std::stop_token& stopToken) {
  // Thread-local by construction: an HttpClient is used by one thread only.
  ClientCache<aeronet::HttpClient> clients(_options.maxBodyBytes);
  for (Job job; nextJob(stopToken, job);) {
    Exchange exchange{
        .request = std::move(job.request), .response = {}, .ticket = job.ticket, .requestId = job.requestId};
    Execute(clients, exchange, *job.progress, _options.maxBodyBytes);
    complete(std::move(exchange));
  }
}

bool Executor::nextJob(const std::stop_token& stopToken, Job& job) {
  std::unique_lock lock(_jobsMutex);
  if (!_jobsCondition.wait(lock, stopToken, [this] { return !_jobs.empty(); })) {
    return false;  // stop requested
  }
  job = std::move(_jobs.front());
  _jobs.pop_front();
  return true;
}

}  // namespace zalie
