// Included by test_mirror.cpp after its fixture helpers.
void concurrentProbeTests() {
    std::mutex rendezvousMutex;
    std::condition_variable rendezvous;
    unsigned entered = 0, active = 0;
    bool overlap = false, rendezvousTimedOut = false;
    HttpFixture server([&](const auto&) {
        std::unique_lock lock(rendezvousMutex);
        ++entered;
        ++active;
        overlap = overlap || active == 2;
        rendezvous.notify_all();
        // Neither response can finish until both same-origin handlers enter.
        // A serialized implementation hits the safety timeout and fails the
        // observed-overlap assertion instead of relying on a speed comparison.
        if (!rendezvous.wait_for(lock, 2s, [&] { return entered == 2; }))
            rendezvousTimedOut = true;
        --active;
        return HttpReply{200, "sample"};
    }, true);
    auto a =
        artifact({server.url("/cn"), server.url("/cn#fragment")}, {server.url("/global"), server.url("/cn")});
    const auto begin = Clock::now();
    const auto results = d::probe(a, nh::Region::China, {}, {2000, 3000, 4000, 1});
    const auto elapsed = Clock::now() - begin;
    bounded(elapsed, 0ms, 4500ms, "Concurrent regional probes safety deadline");
    std::cout << "probe concurrent: candidates=" << results.size() << " total_ms=" << ms(elapsed) << '\n';
    require(results.size() == 2 && results[0].url == a.cn[0] && results[1].url == a.global[0] &&
                results[0].reachable && results[1].reachable,
            "Both regions must run concurrently, deduplicated in deterministic "
            "preferred order");
    const auto log = server.requestLog();
    {
        std::lock_guard lock(rendezvousMutex);
        require(log.size() == 2 && entered == 2 && overlap && !rendezvousTimedOut,
                "Probes did not overlap at the same-origin fixture rendezvous");
    }
    require(!nh::recommendRegion(artifact({a.cn[0]}, {a.cn[0]}), results),
            "A shared endpoint must not imply a regional advantage");
}
void probeDeadlineAndCancelTests() {
    HttpFixture server(
        [](const auto& request) {
            HttpReply reply{200, "sample"};
            reply.pauseAfter = pathOf(request) == "/cn0" ? 1 : 0;
            reply.bodyPause = 5s;
            return reply;
        },
        true);
    auto a = artifact({}, {});
    for (int i = 0; i < 8; ++i) {
        a.cn.push_back(server.url("/cn" + std::to_string(i)));
        a.global.push_back(server.url("/global" + std::to_string(i)));
    }
    auto begin = Clock::now();
    const auto results = d::probe(a, nh::Region::Global, {}, {5000, 5000, 140, 1});
    const auto elapsed = Clock::now() - begin;
    bounded(elapsed, 100ms, 340ms, "Whole-run probe deadline");
    std::cout << "probe deadline: candidates=" << results.size() << " budget_ms=140 total_ms=" << ms(elapsed) << '\n';
    require(results.size() == 16 && std::all_of(results.begin(), results.end(),
                                                [](const auto& p) {
                                                    return !p.reachable && p.milliseconds == 0 &&
                                                           p.bytesPerSecond == 0;
                                                }),
            "A timeout must not invent measurements");
    require(server.requests().size() == 16, "Whole-run test did not start both full regions");
    const auto count = server.requests().size();
    std::stop_source stopped;
    stopped.request_stop();
    try {
        d::probe(a, nh::Region::Auto, stopped.get_token(), {});
        require(false, "Pre-cancelled probe succeeded");
    } catch (const std::runtime_error& error) {
        require(std::string(error.what()).find("cancelled") != std::string::npos, "Pre-cancel error differs");
    }
    require(server.requests().size() == count, "Pre-cancelled probe performed I/O");
    auto pair = artifact({a.cn[0]}, {a.global[0]});
    FetchJob job(
        [&](std::stop_token stop) { d::probe(pair, nh::Region::Global, stop, {5000, 5000, 5000, 1}); });
    await([&] { return server.requests().size() == count + 2; }, "Cancellation probes did not connect");
    begin = Clock::now();
    job.cancel();
    const auto cancelled = Clock::now() - begin;
    bounded(cancelled, 0ms, 250ms, "Probe cancellation");
    std::cout << "probe cancellation: total_ms=" << ms(cancelled) << '\n';
}
void probeMeasurementsTests() {
    HttpFixture server(
        [](const auto& request) {
            const auto path = pathOf(request);
            if (path == "/redirect")
                return HttpReply{302, "redirect body ignored", {"Location: /payload"}, 40ms};
            if (path == "/payload") {
                HttpReply reply{200, std::string(1024, 'x'), {}, 30ms};
                reply.pauseAfter = 0;
                reply.bodyPause = 80ms;
                return reply;
            }
            if (path == "/cap") {
                HttpReply reply{200, payload()};
                reply.pauseAfter = 65536;
                reply.bodyPause = 5s;
                return reply;
            }
            if (path == "/bad-range")
                return HttpReply{206, "x", {"Content-Range: bytes 1-1/2"}};
            if (path == "/valid-range")
                return HttpReply{206, "0123456789", {"Content-Range: bytes 0-9/100"}};
            if (path == "/short-range")
                return HttpReply{206, "x", {"Content-Range: bytes 0-99/100"}};
            if (path == "/long-range")
                return HttpReply{206, "xx", {"Content-Range: bytes 0-0/100"}};
            if (path == "/truncated")
                return HttpReply{200, "x", {}, {}, 100};
            if (path == "/empty")
                return HttpReply{200, ""};
            if (path == "/error")
                return HttpReply{503, "error body must not be measured"};
            if (path == "/unsafe-redirect")
                return HttpReply{302, "", {"Location: http://user:password@public.invalid/secret"}};
            if (path == "/duplicate-range")
                return HttpReply{206, "x", {"Content-Range: bytes 0-0/1", "Content-Range: bytes 0-0/1"}};
            if (path == "/loop")
                return HttpReply{302, "", {"Location: /loop"}, 45ms};
            return HttpReply{200, "x"};
        },
        true);
    auto results =
        d::probe(artifact({}, {server.url("/redirect")}), nh::Region::Global, {}, {500, 500, 500, 1});
    require(results[0].reachable && results[0].milliseconds >= 130 && results[0].milliseconds < 400 &&
                results[0].bytesPerSecond > 0 && results[0].bytesPerSecond <= 1024 / 0.13,
            "Measurements must include redirect and wait for the first payload byte");
    const auto begin = Clock::now();
    results = d::probe(artifact({}, {server.url("/cap")}), nh::Region::Global, {}, {500, 500, 500, 1});
    const auto elapsed = Clock::now() - begin;
    bounded(elapsed, 0ms, 250ms, "64 KiB probe cap");
    require(results[0].reachable && results[0].bytesPerSecond > 0 &&
                results[0].bytesPerSecond >= 65536 / std::chrono::duration<double>(elapsed).count() * 0.9,
            "A range-ignoring response must stop at the real bounded payload sample");
    results = d::probe(artifact({}, {server.url("/valid-range")}), nh::Region::Global, {}, {});
    require(results.size() == 1 && results[0].reachable && results[0].bytesPerSecond > 0,
            "A complete valid nonempty 206 sample must remain usable");
    auto failures =
        artifact({}, {server.url("/empty"), server.url("/error"), server.url("/bad-range"),
                      server.url("/short-range"), server.url("/long-range"), server.url("/truncated"),
                      server.url("/unsafe-redirect"), server.url("/duplicate-range"), server.url("/loop")});
    const auto start = Clock::now();
    results = d::probe(failures, nh::Region::Global, {}, {500, 500, 140, 1});
    bounded(Clock::now() - start, 100ms, 340ms, "Redirect chain shares whole-run deadline");
    require(results.size() == failures.global.size() &&
                std::none_of(results.begin(), results.end(),
                             [](const auto& p) { return p.reachable || p.milliseconds || p.bytesPerSecond; }),
            "Empty/error/bad-range/truncated/deadline payloads invented success");
    auto unsafe = artifact({"http://public.invalid/", "https://user:password@example.invalid/"}, {});
    results = d::probe(unsafe, nh::Region::China, {}, {});
    require(results.size() == 2 && !results[0].reachable && !results[1].reachable,
            "Unsafe URL was accepted as a probe target");
}
void probeRecommendationTests() {
    const std::string cn = "https://cn.example/sample", global = "https://global.example/sample";
    require(nh::sameProbeEndpoint("HTTPS://CN.EXAMPLE:443/sample#fragment", cn) &&
                !nh::sameProbeEndpoint(cn, global) &&
                !nh::sameProbeEndpoint("http://public.invalid/", "http://public.invalid/") &&
                !nh::sameProbeEndpoint("", ""),
            "Public endpoint equality must share probe normalization and reject invalid targets");
    const auto a = artifact({cn}, {global});
    std::vector<nh::Probe> results{{cn, true, 30, 2000}, {global, true, 30, 1000}};
    require(nh::recommendRegion(a, results) == nh::Region::China, "Faster China candidate not recommended");
    std::reverse(results.begin(), results.end());
    require(nh::recommendRegion(a, results) == nh::Region::China, "Recommendation depends on result order");
    results = {{cn, true, 30, 1000}, {global, true, 30, 2000}};
    require(nh::recommendRegion(a, results) == nh::Region::Global, "Faster global candidate not recommended");
    results = {{cn, true, 10, 1000}, {global, true, 60, 1000}};
    require(nh::recommendRegion(a, results) == nh::Region::China, "Latency tie-break absent");
    results[0].milliseconds = 60;
    require(!nh::recommendRegion(a, results), "Equal regional measurements invented an advantage");
    results[0].bytesPerSecond = 1050;
    require(!nh::recommendRegion(a, results), "Measurement noise invented an advantage");
    results = {{cn, false, 0, 0}, {global, false, 0, 0}};
    require(!nh::recommendRegion(a, results), "Failed regions received a recommendation");
    results[1] = {global, true, 10, 1000};
    require(nh::recommendRegion(a, results) == nh::Region::Global, "Sole reachable region not recommended");
    auto shared = artifact({cn, global}, {global, cn});
    results[0] = {cn, true, 20, 2000};
    require(!nh::recommendRegion(shared, results), "Fully shared source lists invented a regional winner");
    shared = artifact({cn + "#fragment"}, {cn});
    require(!nh::recommendRegion(shared, results), "Equivalent shared targets invented a winner");
    results = {{cn, true, 20, std::numeric_limits<double>::infinity()},
               {global, true, 20, std::numeric_limits<double>::quiet_NaN()}};
    require(!nh::recommendRegion(a, results), "Nonfinite measurements used as recommendation evidence");
    require(!nh::recommendRegion(a, {{"https://unlisted.example/", true, 1, 99999}}),
            "Unlisted source used as regional recommendation evidence");
}
void mirrorProbeTests() {
    concurrentProbeTests();
    probeDeadlineAndCancelTests();
    probeMeasurementsTests();
    probeRecommendationTests();
}
