// Integration tests of the load runner: real HTTP exchanges with a local aeronet server.

#include "zalie/load-runner.hpp"

#include <gtest/gtest.h>

#include <aeronet/http-method.hpp>
#include <aeronet/http-request-view.hpp>
#include <aeronet/http-response.hpp>
#include <aeronet/http-server-config.hpp>
#include <aeronet/router.hpp>
#include <aeronet/single-http-server.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "zalie/collection.hpp"
#include "zalie/data-file.hpp"
#include "zalie/file-io.hpp"
#include "zalie/key-value.hpp"
#include "zalie/load-plan.hpp"
#include "zalie/load-settings.hpp"
#include "zalie/method.hpp"
#include "zalie/raw-chars.hpp"
#include "zalie/request.hpp"
#include "zalie/resolved-request.hpp"
#include "zalie/variables.hpp"

namespace zalie {
namespace {

using namespace std::chrono_literals;

constexpr std::string_view kBody = "hello";
constexpr std::size_t kClass2xx = static_cast<std::size_t>(LoadClass::status2xx);
constexpr std::size_t kClass3xx = static_cast<std::size_t>(LoadClass::status3xx);
constexpr std::size_t kClass4xx = static_cast<std::size_t>(LoadClass::status4xx);
constexpr std::size_t kClass5xx = static_cast<std::size_t>(LoadClass::status5xx);
constexpr std::size_t kClassError = static_cast<std::size_t>(LoadClass::error);
// Once /throttled receives more than this many requests in one second, it asks to slow down for good. Between the
// minimum rate of the adaptive test and its double: only a raised rate gets there. At 100 per second, the send slots
// are 10 ms apart and each connection holds at most one late request: at most 101 + 8 in one second.
constexpr std::size_t kThrottleRate = 120;

class LoadRunnerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    aeronet::Router router;
    router.setPath(aeronet::http::Method::GET, "/ok", [this](const aeronet::HttpRequestView& req) {
      _hits.fetch_add(1, std::memory_order_relaxed);
      return req.makeResponse(200, kBody, "text/plain");
    });
    // Each code in turn: with one connection, the counts are exact.
    router.setPath(aeronet::http::Method::GET, "/mixed", [this](const aeronet::HttpRequestView& req) {
      static constexpr std::array<aeronet::http::StatusCode, 5> kCodes = {200, 204, 302, 404, 500};
      const std::uint64_t hit = _hits.fetch_add(1, std::memory_order_relaxed);
      return req.makeResponse(kCodes[hit % kCodes.size()]);
    });
    // Overloaded by a rate: asks to slow down. The server has one thread: only this handler touches the hit times.
    router.setPath(aeronet::http::Method::GET, "/throttled", [this](const aeronet::HttpRequestView& req) {
      const std::uint64_t hit = _hits.fetch_add(1, std::memory_order_relaxed);
      const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
      std::chrono::steady_clock::time_point& hitTime = _hitTimes[hit % kThrottleRate];  // of 'hit - kThrottleRate'
      _throttling = _throttling || (hit >= kThrottleRate && now - hitTime < 1s);
      hitTime = now;
      return _throttling ? req.makeResponse(429) : req.makeResponse(200, kBody, "text/plain");
    });
    router.setPath(aeronet::http::Method::POST, "/capture", [this](const aeronet::HttpRequestView& req) {
      {
        std::scoped_lock lock(_capturedMutex);
        _capturedBody = std::string(req.body());
        _capturedHeader = std::string(req.headerValueOrEmpty("x-custom"));
        _capturedContentType = std::string(req.headerValueOrEmpty("content-type"));
        _capturedUserAgent = std::string(req.headerValueOrEmpty("user-agent"));
        _capturedAcceptEncoding = std::string(req.headerValueOrEmpty("accept-encoding"));
      }
      _hits.fetch_add(1, std::memory_order_relaxed);
      return req.makeResponse(200, kBody, "text/plain");
    });
    router.setPath(aeronet::http::Method::GET, "/seen", [this](const aeronet::HttpRequestView& req) {
      {
        std::scoped_lock lock(_capturedMutex);
        std::string entry;
        for (const auto& [key, value] : req.queryParamsRange()) {  // in the order of the URL
          entry += std::string(key) + "=" + std::string(value) + ";";
        }
        _seen.push_back(std::move(entry));
      }
      return req.makeResponse(200, kBody, "text/plain");
    });
    router.setPath(aeronet::http::Method::GET, "/slow", [](const aeronet::HttpRequestView& req) {
      std::this_thread::sleep_for(200ms);
      return req.makeResponse(200, kBody, "text/plain");
    });
    router.setPath(aeronet::http::Method::GET, "/stall", [](const aeronet::HttpRequestView& req) {
      std::this_thread::sleep_for(1050ms);
      return req.makeResponse(200, kBody, "text/plain");
    });
    _server = std::make_unique<aeronet::SingleHttpServer>(
        aeronet::HttpServerConfig{}.withPort(0).withKeepAliveTimeout(5s).withPollInterval(20ms), std::move(router));
    _port = _server->port();
    _server->start();
  }

  void TearDown() override { _server.reset(); }

  [[nodiscard]] std::string url(std::string_view path) const {
    return "http://127.0.0.1:" + std::to_string(_port) + std::string(path);
  }

  [[nodiscard]] ResolvedRequest makeRequest(std::string_view path, Method method = Method::get) const {
    ResolvedRequest req;
    req.method = method;
    req.url = req.strings.store(url(path));
    return req;
  }

  // Runs until the end and returns the final state.
  static std::shared_ptr<const LoadSnapshot> runToEnd(ResolvedRequest request, const LoadOptions& options) {
    LoadRunner runner(std::move(request), options);
    EXPECT_TRUE(runner.waitForCompletion(30s));
    std::shared_ptr<const LoadSnapshot> snapshot = runner.snapshot();
    EXPECT_EQ(snapshot->phase, LoadPhase::finished);
    return snapshot;
  }

  [[nodiscard]] std::uint64_t hits() const noexcept { return _hits.load(std::memory_order_relaxed); }

  std::unique_ptr<aeronet::SingleHttpServer> _server;
  std::atomic<std::uint64_t> _hits{0};
  std::array<std::chrono::steady_clock::time_point, kThrottleRate> _hitTimes{};
  std::mutex _capturedMutex;
  std::string _capturedBody;
  std::string _capturedHeader;
  std::string _capturedContentType;
  std::string _capturedUserAgent;
  std::string _capturedAcceptEncoding;
  std::vector<std::string> _seen;
  std::uint16_t _port{0};
  bool _throttling{false};
};

// A run bounded by its number of requests only.
LoadOptions RequestsOnly(std::uint64_t maxRequests, std::uint32_t connections) {
  return {.maxRequests = maxRequests, .durationMs = 0, .connections = connections, .maxConnections = connections};
}

// The time series of a run, to explain a failure on a machine that only the CI has: per second, the target rate, the
// requests and their median and p90 response times.
std::string DescribeSeries(const LoadSnapshot& snapshot) {
  std::string text = "series (target rate / requests / p50 us / p90 us):";
  for (const LoadSecond& point : snapshot.series) {
    text += ' ' + std::to_string(point.targetRate) + '/' + std::to_string(point.requests()) + '/' +
            std::to_string(point.p50Ns / 1000) + '/' + std::to_string(point.p90Ns / 1000);
  }
  return text;
}

TEST(LoadConnectionsTest, DefaultsToTheNumberOfVCpusWhichIsAlsoTheLimit) {
  const std::uint32_t vCpus = std::max(std::thread::hardware_concurrency(), 1U);
  EXPECT_EQ(LoadConnections({}), vCpus);
  EXPECT_EQ(LoadConnections({.connections = vCpus + 10}), vCpus);
  EXPECT_EQ(LoadConnections({.connections = 1}), 1U);
}

TEST(LoadConnectionsTest, TheLimitCanBeRaised) {
  const std::uint32_t vCpus = std::max(std::thread::hardware_concurrency(), 1U);
  EXPECT_EQ(LoadConnections({.connections = vCpus + 10, .maxConnections = vCpus + 10}), vCpus + 10);
  EXPECT_EQ(LoadConnections({.connections = vCpus + 10, .maxConnections = vCpus + 5}), vCpus + 5);
}

TEST_F(LoadRunnerTest, StopsAfterTheRequestLimit) {
  const auto snapshot = runToEnd(makeRequest("/ok"), RequestsOnly(200, 4));
  EXPECT_EQ(snapshot->connections, 4U);
  EXPECT_EQ(snapshot->requests(), 200U);
  EXPECT_EQ(hits(), 200U);
  EXPECT_EQ(snapshot->counts[kClass2xx], 200U);
  ASSERT_EQ(snapshot->statuses.size(), 1U);
  EXPECT_EQ(snapshot->statuses[0].status, 200);
  EXPECT_EQ(snapshot->statuses[0].count, 200U);
  EXPECT_EQ(snapshot->bodyBytes, 200U * kBody.size());
  EXPECT_EQ(snapshot->minBodyBytes, kBody.size());
  EXPECT_EQ(snapshot->maxBodyBytes, kBody.size());
  EXPECT_GT(snapshot->elapsedSeconds, 0.0);
  EXPECT_LT(snapshot->elapsedSeconds, 30.0);
  EXPECT_GT(snapshot->meanRequestsPerSecond, 0.0);
  EXPECT_GE(snapshot->peakRequestsPerSecond, snapshot->meanRequestsPerSecond);
  EXPECT_EQ(snapshot->inFlight, 0U);
  EXPECT_TRUE(snapshot->setupError.empty());
}

TEST_F(LoadRunnerTest, MeasuresTheHeadAndTheEndOfTheBody) {
  const auto snapshot = runToEnd(makeRequest("/ok"), RequestsOnly(100, 2));
  EXPECT_EQ(snapshot->head.count, 100U);
  EXPECT_EQ(snapshot->total.count, 100U);
  EXPECT_EQ(snapshot->byClass[kClass2xx].count, 100U);
  EXPECT_GT(snapshot->total.minNs, 0U);
  EXPECT_LE(snapshot->head.minNs, snapshot->total.minNs);
  EXPECT_LE(snapshot->head.maxNs, snapshot->total.maxNs);
  EXPECT_LE(snapshot->total.p50Ns, snapshot->total.p99Ns);
  EXPECT_LE(snapshot->total.p99Ns, snapshot->total.maxNs);
  EXPECT_GT(snapshot->total.meanNs, 0.0);
  EXPECT_EQ(snapshot->totalHistogram.count(), 100U);
  EXPECT_EQ(snapshot->headHistogram.count(), 100U);
}

TEST_F(LoadRunnerTest, StopsAtTheDuration) {
  const auto snapshot = runToEnd(makeRequest("/ok"), {.durationMs = 300, .connections = 2, .maxConnections = 2});
  EXPECT_GT(snapshot->requests(), 0U);
  EXPECT_NEAR(snapshot->elapsedSeconds, 0.3, 1e-6);
}

TEST_F(LoadRunnerTest, TheFirstLimitReachedEndsTheRun) {
  const auto snapshot =
      runToEnd(makeRequest("/ok"), {.maxRequests = 20, .durationMs = 25000, .connections = 1, .maxConnections = 1});
  EXPECT_EQ(snapshot->requests(), 20U);
  EXPECT_LT(snapshot->elapsedSeconds, 20.0);
}

TEST_F(LoadRunnerTest, TheRateCapHoldsAcrossTheConnections) {
  const auto snapshot = runToEnd(
      makeRequest("/ok"), {.durationMs = 500, .maxRequestsPerSecond = 100, .connections = 4, .maxConnections = 4});
  EXPECT_LE(snapshot->requests(), 51U);
  EXPECT_GE(snapshot->requests(), 25U);
  EXPECT_DOUBLE_EQ(snapshot->targetRequestsPerSecond, 0.0);  // a fixed rate
  ASSERT_FALSE(snapshot->series.empty());
  EXPECT_EQ(snapshot->series[0].targetRate, 0U);
}

// The first raise of an adaptive rate, and the requests per second the server received right after it.
struct FirstRaise {
  std::string series;  // DescribeSeries of the run
  double rate{0.0};    // the raised rate, 0 if it did not rise in time
  double requestsPerSecond{0.0};
  RateState state{RateState::rampUp};
};

// The first measure of an adaptive rate has no baseline to compare its response times with: unless requests fail, it is
// healthy and the rate rises, whatever the machine. The next ones judge the response times against that baseline, which
// a busy machine makes noisy: on the macOS runners, a few slow responses of a fast local server look like an overload
// and end the ramp up. The sequence of the rates is tested on synthetic measures (rate-controller_test.cpp); these
// tests check what the runner adds, the requests follow a new rate at once. They run alone (RUN_SERIAL, see
// tests/CMakeLists.txt): they count requests that the tests running meanwhile would slow down.
class AdaptiveRateTest : public LoadRunnerTest {
 protected:
  // Waits for the first raise of the rate of 'runner' above 'startRate', then counts the requests the server receives
  // for half a second: the next decision comes about one second after the raise, they all follow the raised rate. Stops
  // the run.
  FirstRaise measureFirstRaise(LoadRunner& runner, double startRate) {
    FirstRaise raise;
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + 10s;
    std::shared_ptr<const LoadSnapshot> snapshot = runner.snapshot();
    while (snapshot->targetRequestsPerSecond <= startRate && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(5ms);
      snapshot = runner.snapshot();
    }
    if (snapshot->targetRequestsPerSecond > startRate) {
      raise.rate = snapshot->targetRequestsPerSecond;
      raise.state = snapshot->rateState;
      const std::uint64_t hitsBefore = hits();
      const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
      std::this_thread::sleep_for(500ms);
      const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - begin;
      raise.requestsPerSecond = static_cast<double>(hits() - hitsBefore) / elapsed.count();
    }
    runner.stop();
    EXPECT_TRUE(runner.waitForCompletion(10s));
    raise.series = DescribeSeries(*runner.snapshot());
    return raise;
  }
};

TEST_F(AdaptiveRateTest, RisesWhileHealthyAndBacksOffWhenThrottled) {
  // 100 requests per second, doubled after a healthy measure: the server asks to slow down (429) from then on, the rate
  // backs off to 100. The second at 200 is usually the third one, but a busy machine can miss the rate of a measure
  // (client limited, measured again) or see slower responses (small steps): the run lasts until the back off. Enough
  // connections to reach the rates even when the sleeps or the responses take tens of milliseconds (macOS runners).
  LoadRunner runner(
      makeRequest("/throttled"),
      {.durationMs = 40000, .minRequestsPerSecond = 100, .connections = 8, .maxConnections = 8, .adaptiveRate = true});
  const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + 30s;
  std::shared_ptr<const LoadSnapshot> snapshot = runner.snapshot();
  while ((snapshot->rateState != RateState::failing || snapshot->statuses.empty() ||
          snapshot->statuses.back().status != 429) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(20ms);
    snapshot = runner.snapshot();
  }
  runner.stop();
  ASSERT_TRUE(runner.waitForCompletion(10s));
  snapshot = runner.snapshot();
  SCOPED_TRACE(DescribeSeries(*snapshot) + ", server hits " + std::to_string(hits()) + ", measured " +
               std::to_string(snapshot->requests()));
  ASSERT_FALSE(snapshot->series.empty());
  EXPECT_EQ(snapshot->series.front().targetRate, 100U);
  EXPECT_TRUE(std::ranges::any_of(snapshot->series, [](const LoadSecond& point) { return point.targetRate > 100; }));
  // Throttled: the connections followed the raised rate, a rate of 100 never gets there.
  ASSERT_FALSE(snapshot->statuses.empty());
  EXPECT_EQ(snapshot->statuses.back().status, 429);
  EXPECT_DOUBLE_EQ(snapshot->targetRequestsPerSecond, 100.0);
  EXPECT_EQ(snapshot->rateState, RateState::failing);
  EXPECT_GE(snapshot->sustainedRequestsPerSecond, 95.0);   // reached before raising the rate
  EXPECT_LT(snapshot->sustainedRequestsPerSecond, 200.0);  // the doubled rate was not healthy
  EXPECT_GT(snapshot->baselineP50Ns, 0U);
}

TEST_F(AdaptiveRateTest, ARaisedRateAppliesAtOnceWhateverTheConnections) {
  // 16 connections at 20 requests per second each hold a send slot, 50 ms apart: if they kept them, the doubled rate
  // would wait 0.8 s for them (20 per second meanwhile), its seconds would look short of their target and the rate
  // would fall back (client limited).
  LoadRunner runner(
      makeRequest("/ok"),
      {.durationMs = 40000, .minRequestsPerSecond = 20, .connections = 16, .maxConnections = 16, .adaptiveRate = true});
  const FirstRaise raise = measureFirstRaise(runner, 20.0);
  SCOPED_TRACE(raise.series);
  EXPECT_DOUBLE_EQ(raise.rate, 40.0);
  EXPECT_EQ(raise.state, RateState::rampUp);
  EXPECT_GE(raise.requestsPerSecond, 0.75 * raise.rate);
}

TEST_F(AdaptiveRateTest, TheBisectionJumpsAtOnceToTheMiddleOfItsRange) {
  // From 20 to 2000: the geometric middle, 200, ten times the first rate. The send slots of the first rate would hold
  // 20 requests per second for 0.8 s.
  LoadRunner runner(makeRequest("/ok"), {.durationMs = 40000,
                                         .maxRequestsPerSecond = 2000,
                                         .minRequestsPerSecond = 20,
                                         .connections = 16,
                                         .maxConnections = 16,
                                         .adaptiveRate = true});
  const FirstRaise raise = measureFirstRaise(runner, 20.0);
  SCOPED_TRACE(raise.series);
  EXPECT_DOUBLE_EQ(raise.rate, 200.0);
  EXPECT_EQ(raise.state, RateState::search);
  EXPECT_GE(raise.requestsPerSecond, 0.75 * raise.rate);
}

TEST(LoadOptions, TheAdaptiveRateComesFromTheSettings) {
  LoadSettings settings;
  settings.adaptiveRate = true;
  settings.minRequestsPerSecond = 50;
  settings.maxRequestsPerSecond = 5000;
  settings.maxP99Ms = 12.5;
  const LoadOptions options = MakeLoadOptions(settings);
  EXPECT_TRUE(options.adaptiveRate);
  EXPECT_EQ(options.minRequestsPerSecond, 50U);
  EXPECT_EQ(options.maxRequestsPerSecond, 5000U);
  EXPECT_EQ(options.maxP99Ns, 12'500'000U);
  settings.maxP99Ms = -1.0;
  EXPECT_EQ(MakeLoadOptions(settings).maxP99Ns, 0U);
}

TEST_F(LoadRunnerTest, TheWaitOfTheRateCapIsNotALatency) {
  const auto snapshot =
      runToEnd(makeRequest("/ok"),
               {.maxRequests = 8, .durationMs = 0, .maxRequestsPerSecond = 20, .connections = 2, .maxConnections = 2});
  ASSERT_EQ(snapshot->requests(), 8U);
  EXPECT_GE(snapshot->elapsedSeconds, 0.3);       // 7 intervals of 50 ms between the 8 requests
  EXPECT_LT(snapshot->total.p50Ns, 25'000'000U);  // far from the 50 ms between two sends
}

TEST_F(LoadRunnerTest, TheWarmupIsSentButNotCounted) {
  const auto snapshot = runToEnd(
      makeRequest("/ok"),
      {.durationMs = 500, .maxRequestsPerSecond = 100, .warmupMs = 200, .connections = 1, .maxConnections = 1});
  EXPECT_GT(snapshot->requests(), 0U);
  EXPECT_GT(hits(), snapshot->requests() + 5);
  EXPECT_NEAR(snapshot->elapsedSeconds, 0.3, 1e-6);
}

TEST_F(LoadRunnerTest, CountsStatusesByCodeAndByClass) {
  ResolvedRequest request = makeRequest("/mixed");
  request.settings.followRedirects = false;
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(100, 1));
  ASSERT_EQ(snapshot->statuses.size(), 5U);
  std::int16_t previous = 0;
  for (const LoadStatusCount& entry : snapshot->statuses) {
    EXPECT_GT(entry.status, previous);
    EXPECT_EQ(entry.count, 20U);
    previous = entry.status;
  }
  EXPECT_EQ(snapshot->counts[kClass2xx], 40U);
  EXPECT_EQ(snapshot->counts[kClass3xx], 20U);
  EXPECT_EQ(snapshot->counts[kClass4xx], 20U);
  EXPECT_EQ(snapshot->counts[kClass5xx], 20U);
  EXPECT_EQ(snapshot->counts[kClassError], 0U);
  EXPECT_EQ(snapshot->byClass[kClass4xx].count, 20U);
  EXPECT_EQ(snapshot->total.count, 100U);
}

TEST_F(LoadRunnerTest, AConnectionErrorHasNoResponseTime) {
  ResolvedRequest request;
  request.url = request.strings.store("http://127.0.0.1:1/");  // nothing listens on this port
  request.settings.timeoutMs = 2000;
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(2, 1));  // too few to stop the run
  EXPECT_EQ(snapshot->requests(), 2U);
  EXPECT_EQ(snapshot->counts[kClassError], 2U);
  const LoadErrorStats& errors = snapshot->errors[static_cast<std::size_t>(LoadErrorKind::connection)];
  EXPECT_EQ(errors.count, 2U);
  EXPECT_FALSE(errors.firstMessage.empty());
  EXPECT_EQ(snapshot->total.count, 0U);
  EXPECT_EQ(snapshot->head.count, 0U);
  EXPECT_EQ(snapshot->byClass[kClassError].count, 2U);
  EXPECT_TRUE(snapshot->statuses.empty());
  EXPECT_TRUE(snapshot->stopReason.empty());
}

TEST_F(LoadRunnerTest, AServerThatNeverRespondsStopsTheRun) {
  ResolvedRequest request;
  request.url = request.strings.store("http://127.0.0.1:1/");
  request.settings.timeoutMs = 2000;
  // One failure per connection, 3 at least: during the warm-up too.
  const auto snapshot =
      runToEnd(std::move(request), {.durationMs = 25000, .warmupMs = 1000, .connections = 4, .maxConnections = 4});
  EXPECT_EQ(std::string_view(snapshot->stopReason), "No response from the server after 4 requests: connection failed");
  EXPECT_LT(snapshot->elapsedSeconds, 20.0);
  EXPECT_TRUE(snapshot->setupError.empty());
  // A single connection: 3 failures, whatever their kind.
  ResolvedRequest slow = makeRequest("/slow");
  slow.settings.timeoutMs = 50;
  const auto timedOut = runToEnd(std::move(slow), {.durationMs = 25000, .connections = 1, .maxConnections = 1});
  EXPECT_EQ(std::string_view(timedOut->stopReason),
            "No response from the server after 3 requests: operation timed out");
  EXPECT_EQ(timedOut->errors[static_cast<std::size_t>(LoadErrorKind::timeout)].count, 3U);
}

TEST_F(LoadRunnerTest, ATimeoutIsAnErrorOfItsOwnKind) {
  ResolvedRequest request = makeRequest("/slow");
  request.settings.timeoutMs = 50;
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(2, 1));
  EXPECT_EQ(snapshot->errors[static_cast<std::size_t>(LoadErrorKind::timeout)].count, 2U);
  EXPECT_EQ(snapshot->counts[kClassError], 2U);
}

TEST_F(LoadRunnerTest, StoppingByHandEndsTheRunEarly) {
  LoadRunner runner(makeRequest("/ok"), {.durationMs = 25000, .connections = 2, .maxConnections = 2});
  std::this_thread::sleep_for(150ms);
  runner.stop();
  ASSERT_TRUE(runner.waitForCompletion(10s));
  const auto snapshot = runner.snapshot();
  EXPECT_EQ(snapshot->phase, LoadPhase::finished);
  EXPECT_GT(snapshot->requests(), 0U);
  EXPECT_GE(hits(), snapshot->requests());
  EXPECT_LT(snapshot->elapsedSeconds, 10.0);
}

TEST_F(LoadRunnerTest, DestroyingARunningRunnerStopsIt) {
  const auto start = std::chrono::steady_clock::now();
  {
    LoadRunner runner(makeRequest("/ok"), {.durationMs = 25000, .connections = 2, .maxConnections = 2});
    std::this_thread::sleep_for(50ms);
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);
}

TEST_F(LoadRunnerTest, StopInterruptsTheWaitOfALowRateCap) {
  LoadRunner runner(makeRequest("/ok"),
                    {.durationMs = 25000, .maxRequestsPerSecond = 1, .connections = 4, .maxConnections = 4});
  std::this_thread::sleep_for(50ms);
  runner.stop();
  EXPECT_TRUE(runner.waitForCompletion(5s));
}

TEST_F(LoadRunnerTest, TheTimeSeriesCoversTheRun) {
  const auto snapshot = runToEnd(
      makeRequest("/ok"), {.durationMs = 1300, .maxRequestsPerSecond = 200, .connections = 1, .maxConnections = 1});
  ASSERT_EQ(snapshot->series.size(), 2U);
  EXPECT_EQ(snapshot->firstSecond, 0U);
  EXPECT_FLOAT_EQ(snapshot->series[0].seconds, 1.0F);
  EXPECT_NEAR(snapshot->series[1].seconds, 0.3F, 0.01F);
  EXPECT_GE(snapshot->series[0].requests(), 50U);
  EXPECT_LE(snapshot->series[0].requests(), 215U);
  EXPECT_GT(snapshot->series[0].p50Ns, 0U);
  EXPECT_LE(snapshot->series[0].p50Ns, snapshot->series[0].p99Ns);
  EXPECT_EQ(snapshot->series[0].requests() + snapshot->series[1].requests(), snapshot->requests());
  EXPECT_EQ(snapshot->series[0].bodyBytes + snapshot->series[1].bodyBytes, snapshot->bodyBytes);
}

TEST_F(LoadRunnerTest, AStallLeavesEmptySecondsInTheTimeSeries) {
  // Responses after 1.05 s and 2.1 s at the earliest: nothing completes during the first second, and the deadline
  // leaves room for a slow scheduler (the second response must arrive before it to be counted).
  const auto snapshot = runToEnd(makeRequest("/stall"), {.durationMs = 2900, .connections = 1, .maxConnections = 1});
  ASSERT_EQ(snapshot->series.size(), 3U);
  EXPECT_EQ(snapshot->series[0].requests(), 0U);
  EXPECT_EQ(snapshot->series[0].inFlight, 1U);
  EXPECT_EQ(snapshot->series[1].requests(), 1U);
  EXPECT_EQ(snapshot->series[2].requests(), 1U);
  EXPECT_NEAR(snapshot->series[2].seconds, 0.9F, 0.01F);
}

TEST_F(LoadRunnerTest, SendsTheHeadersAndTheBody) {
  ResolvedRequest request = makeRequest("/capture", Method::post);
  request.headers.push_back({"X-Custom", "yes"});
  request.headers.push_back({"Content-Type", "application/json"});
  request.headers.push_back({"User-Agent", "load-test"});  // replaces the default one of the client
  request.headers.push_back({"Accept-Encoding", "br"});    // same (one line received: no "," join)
  request.body.append(std::string_view{R"({"a":1})"});
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(3, 1));
  EXPECT_EQ(snapshot->counts[kClass2xx], 3U);
  std::scoped_lock lock(_capturedMutex);
  EXPECT_EQ(_capturedBody, R"({"a":1})");
  EXPECT_EQ(_capturedHeader, "yes");
  EXPECT_EQ(_capturedContentType, "application/json");
  EXPECT_EQ(_capturedUserAgent, "load-test");
  EXPECT_EQ(_capturedAcceptEncoding, "br");
}

TEST_F(LoadRunnerTest, ReportsTheHeadersThatAreNotSent) {
  ResolvedRequest request = makeRequest("/ok");
  request.headers.push_back({"Connection", "close"});
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(1, 2));
  ASSERT_EQ(snapshot->warnings.size(), 1U);  // once, not once per connection
  EXPECT_NE(std::string_view(snapshot->warnings[0]).find("Connection"), std::string_view::npos);
}

TEST_F(LoadRunnerTest, ReportsAnInvalidUrl) {
  ResolvedRequest request;
  request.url = request.strings.store("not a url");
  const auto snapshot = runToEnd(std::move(request), RequestsOnly(10, 2));
  EXPECT_FALSE(snapshot->setupError.empty());
  EXPECT_EQ(snapshot->requests(), 0U);
}

TEST_F(LoadRunnerTest, SnapshotsAreImmutableAndIndependentOfTheRunner) {
  std::shared_ptr<const LoadSnapshot> snapshot;
  {
    LoadRunner runner(makeRequest("/ok"), RequestsOnly(10, 1));
    ASSERT_TRUE(runner.waitForCompletion(10s));
    snapshot = runner.snapshot();
  }
  EXPECT_EQ(snapshot->requests(), 10U);
}

LoadParameter ListParameter(std::string_view name, std::string_view values) {
  LoadParameter parameter;
  parameter.name.assign(name);
  parameter.source = ValueSource::list;
  parameter.listValues.assign(values);
  return parameter;
}

class LoadRunnerPlanTest : public LoadRunnerTest {
 protected:
  [[nodiscard]] std::shared_ptr<const LoadPlan> compile(std::string_view path) {
    _request.url.assign(std::string_view(url(path)));
    const VariableScope scope = MakeScope(_collection, -1);
    return std::make_shared<const LoadPlan>(_request, _collection, scope, _settings,
                                            std::filesystem::temp_directory_path(), _cache);
  }

  Collection _collection;
  Request _request;
  LoadSettings _settings;
  DataFileIndexCache _cache;
};

TEST_F(LoadRunnerPlanTest, EachValueIsSentOncePerPassWhateverTheConnections) {
  _settings.parameters.push_back(ListParameter("term", "a b\nc&d\ne=f\ng/h\ni+j\nk\nl\nm"));
  const auto plan = compile("/seen?q={{term}}");
  ASSERT_TRUE(plan->valid());
  const auto snapshot = [&] {
    LoadRunner runner(plan, {.durationMs = 0, .connections = 4, .maxConnections = 4, .onePass = true});
    EXPECT_TRUE(runner.waitForCompletion(30s));
    return runner.snapshot();
  }();
  EXPECT_EQ(snapshot->counts[kClass2xx], 8U);
  EXPECT_EQ(snapshot->plan, plan);
  std::scoped_lock lock(_capturedMutex);
  EXPECT_EQ(std::set<std::string>(_seen.begin(), _seen.end()),
            (std::set<std::string>{"q=a b;", "q=c&d;", "q=e=f;", "q=g/h;", "q=i+j;", "q=k;", "q=l;", "q=m;"}));
  EXPECT_EQ(_seen.size(), 8U);
}

TEST_F(LoadRunnerPlanTest, AnInvalidPlanEndsTheRunAtOnce) {
  _settings.parameters.push_back(ListParameter("term", ""));
  const auto plan = compile("/seen?q={{term}}");
  ASSERT_FALSE(plan->valid());
  LoadRunner runner(plan, {.durationMs = 25000});
  ASSERT_TRUE(runner.waitForCompletion(10s));
  const auto snapshot = runner.snapshot();
  EXPECT_EQ(snapshot->phase, LoadPhase::finished);
  EXPECT_EQ(std::string_view(snapshot->setupError), "The list is empty");
  EXPECT_EQ(snapshot->requests(), 0U);
  EXPECT_EQ(hits(), 0U);
}

TEST_F(LoadRunnerPlanTest, ARefusedValueIsCountedAndNotSent) {
  LoadParameter parameter;
  parameter.name.assign(std::string_view{"term"});
  parameter.source = ValueSource::randomString;
  parameter.randomLength = 1;
  parameter.randomCharacters.assign(std::string_view{"\n"});
  _settings.parameters.push_back(std::move(parameter));
  _request.headers.push_back(MakeKeyValue("X-Term", "{{term}}"));
  const auto plan = compile("/ok");
  ASSERT_TRUE(plan->valid());
  LoadRunner runner(plan, RequestsOnly(25, 2));
  ASSERT_TRUE(runner.waitForCompletion(30s));
  const auto snapshot = runner.snapshot();
  EXPECT_EQ(snapshot->counts[kClassError], 25U);
  const LoadErrorStats& errors = snapshot->errors[static_cast<std::size_t>(LoadErrorKind::invalidValue)];
  EXPECT_EQ(errors.count, 25U);
  EXPECT_TRUE(errors.firstMessage.contains("line break"));
  EXPECT_EQ(hits(), 0U);
}

TEST_F(LoadRunnerPlanTest, BodiesAndHeadersVaryForEachRequest) {
  _request.method = Method::post;
  _request.bodyMode = BodyMode::json;
  _request.body.assign(std::string_view{R"({"q":"{{term}}"})"});
  _request.headers.push_back(MakeKeyValue("X-Custom", "h-{{term}}"));
  _settings.parameters.push_back(ListParameter("term", "first\nsay \"x\""));
  const auto plan = compile("/capture");
  LoadRunner runner(plan, RequestsOnly(2, 1));
  ASSERT_TRUE(runner.waitForCompletion(30s));
  EXPECT_EQ(runner.snapshot()->counts[kClass2xx], 2U);
  std::scoped_lock lock(_capturedMutex);
  EXPECT_EQ(_capturedBody, R"({"q":"say \"x\""})");
  EXPECT_EQ(_capturedHeader, "h-say \"x\"");
  EXPECT_EQ(_capturedContentType, "application/json");
}

TEST_F(LoadRunnerPlanTest, TheBodyOrItsJsonFieldsVaryForEachRequest) {
  _request.method = Method::post;
  _request.bodyMode = BodyMode::text;
  _request.body.assign(std::string_view{"hello"});
  LoadParameter body = ListParameter("", "first\nsecond");
  body.target = ParameterTarget::body;
  _settings.parameters.push_back(std::move(body));
  const auto send = [&](std::uint64_t nbRequests) {
    LoadRunner runner(compile("/capture"), RequestsOnly(nbRequests, 1));
    ASSERT_TRUE(runner.waitForCompletion(30s));
    EXPECT_EQ(runner.snapshot()->counts[kClass2xx], nbRequests);
  };
  send(2);
  {
    std::scoped_lock lock(_capturedMutex);
    EXPECT_EQ(_capturedBody, "second");
    EXPECT_EQ(_capturedContentType, "text/plain");
  }
  _request.bodyMode = BodyMode::json;
  _request.body.assign(std::string_view{R"({"text": "hello", "n": 1})"});
  _settings.parameters[0] = ListParameter("$.text", "say \"hi\"");
  _settings.parameters[0].target = ParameterTarget::jsonField;
  send(1);
  std::scoped_lock lock(_capturedMutex);
  EXPECT_EQ(_capturedBody, R"({"text": "say \"hi\"", "n": 1})");
  EXPECT_EQ(_capturedContentType, "application/json");
}

TEST_F(LoadRunnerPlanTest, AnInvalidGeneratedUrlIsCountedAndNotSent) {
  _request.url.assign(std::string_view{"{{target}}"});
  _settings.parameters.push_back(ListParameter("target", "ftp://nope"));
  const VariableScope scope = MakeScope(_collection, -1);
  const auto plan = std::make_shared<const LoadPlan>(_request, _collection, scope, _settings,
                                                     std::filesystem::temp_directory_path(), _cache);
  ASSERT_TRUE(plan->valid());
  LoadRunner runner(plan, RequestsOnly(3, 1));
  ASSERT_TRUE(runner.waitForCompletion(30s));
  EXPECT_EQ(runner.snapshot()->errors[static_cast<std::size_t>(LoadErrorKind::invalidValue)].count, 3U);
}

TEST_F(LoadRunnerPlanTest, ReadsItsValuesFromADataFile) {
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "zalie-runner-users.csv";
  std::ofstream(path, std::ios::binary) << "user,token\nann,t1\nbob,t2\ncid,t3\n";
  for (const std::string_view column : {"user", "token"}) {
    LoadParameter parameter;
    parameter.name.assign(column);
    parameter.source = ValueSource::dataFile;
    parameter.filePath.assign(std::string_view(PathToUtf8(path)));
    parameter.fileColumn.assign(column);
    parameter.order = ValueOrder::shuffled;
    _settings.parameters.push_back(std::move(parameter));
  }
  const auto plan = compile("/seen?u={{user}}&t={{token}}");
  ASSERT_TRUE(plan->valid());
  {
    LoadRunner runner(plan, {.durationMs = 0, .connections = 2, .maxConnections = 2, .onePass = true});
    ASSERT_TRUE(runner.waitForCompletion(30s));
    EXPECT_EQ(runner.snapshot()->counts[kClass2xx], 3U);
  }  // joins the threads: Windows cannot delete a file they still have open
  std::filesystem::remove(path);
  std::scoped_lock lock(_capturedMutex);
  EXPECT_EQ(std::set<std::string>(_seen.begin(), _seen.end()),
            (std::set<std::string>{"u=ann;t=t1;", "u=bob;t=t2;", "u=cid;t=t3;"}));
}

TEST_F(LoadRunnerPlanTest, ADataFileChangedBeforeTheRunIsASetupError) {
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "zalie-runner-changed.txt";
  std::ofstream(path, std::ios::binary) << "alpha\nbeta\n";
  LoadParameter parameter;
  parameter.name.assign(std::string_view{"word"});
  parameter.source = ValueSource::dataFile;
  parameter.filePath.assign(std::string_view(PathToUtf8(path)));
  parameter.fileFormat = DataFileFormat::text;
  _settings.parameters.push_back(std::move(parameter));
  const auto plan = compile("/seen?w={{word}}");
  ASSERT_TRUE(plan->valid());
  std::ofstream(path, std::ios::binary | std::ios::trunc) << "x\n";
  {
    LoadRunner runner(plan, RequestsOnly(5, 2));
    ASSERT_TRUE(runner.waitForCompletion(30s));
    EXPECT_TRUE(std::string_view(runner.snapshot()->setupError).contains("changed"));
  }  // joins the threads: Windows cannot delete a file they still have open
  EXPECT_EQ(hits(), 0U);
  std::filesystem::remove(path);
}

TEST_F(LoadRunnerTest, WakesTheEventLoopAtEachSnapshot) {
  std::atomic<int> nbWakes{0};
  LoadOptions options{.durationMs = 350, .connections = 1, .maxConnections = 1};
  options.wakeFn = [](void* pUserData) { static_cast<std::atomic<int>*>(pUserData)->fetch_add(1); };
  options.pWakeUserData = &nbWakes;
  const auto snapshot = runToEnd(makeRequest("/ok"), options);
  EXPECT_GE(snapshot->requests(), 1U);
  EXPECT_GE(nbWakes.load(), 2);  // at least one snapshot during the run, and the final one
  EXPECT_LE(nbWakes.load(), 8);  // about 10 per second: not one per request
}

TEST_F(LoadRunnerTest, ReportsLiveStatisticsDuringTheRun) {
  LoadRunner runner(makeRequest("/ok"), {.durationMs = 800, .connections = 1, .maxConnections = 1});
  std::this_thread::sleep_for(400ms);
  const auto snapshot = runner.snapshot();
  EXPECT_EQ(snapshot->phase, LoadPhase::running);
  EXPECT_GT(snapshot->requests(), 0U);
  EXPECT_GT(snapshot->elapsedSeconds, 0.0);
  ASSERT_TRUE(runner.waitForCompletion(10s));
  EXPECT_EQ(runner.snapshot()->phase, LoadPhase::finished);
}

}  // namespace
}  // namespace zalie
