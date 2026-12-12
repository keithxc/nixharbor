// Included after the shared store fixture and history helpers.
Json report(Store& store, const Catalog& catalog = {},
            const std::optional<MirrorCheck>& mirrors = std::nullopt) {
    return Json::parse(store.diagnostics(catalog, mirrors));
}
void excludes(const std::string& bytes, const std::vector<std::string>& secrets) {
    for (const auto& secret : secrets)
        check(bytes.find(secret) == std::string::npos, "diagnostics leaked sensitive data");
}
void diagnosticsContentTests() {
    Fixture f;
    Store store(f.state, f.cache);
    const std::vector<App> apps{f.app()};
    const Catalog positional{4, apps};
    const Catalog empty{};
    check(positional.version == 4 && positional.apps == apps && empty.version == 0 && empty.apps.empty(),
          "ordinary positional/default Catalog initialization lost source compatibility");
    const std::string token = "ghp_ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    installVersion(store, f, "1.2.3");
    installVersion(store, f, token);
    installVersion(store, f, "4.0.0", "gimp");
    Catalog unverified;
    unverified.version = 12345;
    auto malicious = f.app("my-private-app", "SECRET12345");
    malicious.publisher = "private user text";
    unverified.apps.push_back(malicious);
    const std::string address = "https://user:password@private.example/127.0.0.1?token=secret";
    MirrorCheck mirrors{"vlc", Region::China,
        {{address, true, 12, std::numeric_limits<double>::quiet_NaN()},
         {address, false, 30, std::numeric_limits<double>::infinity()},
         {address, true, -1, -1},
         {address, true, std::numeric_limits<long>::max(), 1e300},
         {address, true, 28, 42}}};
    const auto bytes = store.diagnostics(unverified, mirrors);
    const auto value = Json::parse(bytes);
    check(value.at("schemaVersion") == 1, "diagnostics schema missing");
    check(value.at("catalog") == Json{{"catalogVersion", nullptr}, {"sha256", nullptr}, {"keyId", nullptr}},
          "unverified catalog claims an identity");
    check(value.at("installed").size() == 2, "retired catalog apps missing from real manifest");
    for (const auto& item : value.at("installed")) {
        check(specs().contains(item.at("appId").get<std::string>()), "unreviewed app ID exported");
        if (item.at("appId") == "vlc")
            check(item.at("version").is_null() && item.at("previousVersion") == "1.2.3",
                  "token-shaped installed version leaked or previous version missing");
        else
            check(item.at("appId") == "gimp" && item.at("version") == "4.0.0",
                  "real installed version missing");
    }
    check(value.at("disk").at("dataAvailableBytes").is_number_unsigned() &&
              value.at("disk").at("cacheAvailableBytes").is_number_unsigned(),
          "applicable filesystem space missing");
    const auto& mirror = value.at("mirrorCheck");
    check(mirror.at("appId") == "vlc" && mirror.at("region") == "china" &&
              mirror.at("reachable") == 4 && mirror.at("total") == 5,
          "mirror app/region or reachability summary wrong");
    check(mirror.at("latencyMs") == Json{{"samples", 2}, {"min", 12.0}, {"max", 28.0}, {"mean", 20.0}},
          "invalid mirror latency entered summary");
    excludes(bytes, {token, "my-private-app", "SECRET12345", "private user text", "private.example",
                     "password", "127.0.0.1", "https:", "?token=", f.root.string(), "Controlled"});
    check(report(store).at("mirrorCheck").is_null(), "missing mirror result invented measurements");
    mirrors.appId = "secret-app";
    check(report(store, {}, mirrors).at("mirrorCheck").is_null(), "unreviewed mirror app exported");
    mirrors.appId = "vlc";
    mirrors.region = static_cast<Region>(999);
    check(report(store, {}, mirrors).at("mirrorCheck").is_null(), "invalid mirror region exported");
    mirrors.region = Region::Global;
    mirrors.results = {{address, false, -50, 0}};
    check(report(store, {}, mirrors).at("mirrorCheck").at("latencyMs").at("mean").is_null(),
          "unreachable mirror invented latency");
    mirrors.results.assign(100, Probe{address, true, 0, 0});
    check(report(store, {}, mirrors).at("mirrorCheck").at("total") == 16,
          "externally supplied mirror list is unbounded");
    // A path is unavailable after construction; space lookup must return null.
    fs::rename(f.cache, f.root / "unavailable-cache");
    check(report(store).at("disk").at("cacheAvailableBytes").is_null(), "unavailable disk has free space");
    for (const auto& version : {"ABCDEF123456", "AKIAABCDEFGHIJKLMNOP", "1.2.3-privateToken", "1234567890123456"}) {
        auto ledger = manifest(f.state);
        ledger["apps"]["vlc"]["version"] = version;
        atomicWrite(f.state / "installed.json", ledger.dump());
        const auto text = store.diagnostics({}, std::nullopt);
        excludes(text, {version});
    }
    // An already-open store still exports useful diagnostics if its ledger fails.
    const auto beforeUnavailable = report(store, unverified, mirrors);
    auto ledger = manifest(f.state);
    ledger["apps"]["vlc"]["version"] = "https://user:password@private.example/private user text";
    atomicWrite(f.state / "installed.json", ledger.dump());
    auto partial = report(store, unverified, mirrors);
    check(partial.at("installed").is_null() && partial.at("catalog") == beforeUnavailable.at("catalog") &&
              partial.at("mirrorCheck") == beforeUnavailable.at("mirrorCheck") &&
              partial.at("transactions") == beforeUnavailable.at("transactions") &&
              partial.at("disk").at("dataAvailableBytes").is_number_unsigned(),
          "invalid ledger suppressed unrelated diagnostics or appeared empty");
    excludes(partial.dump(), {"private.example", "password", "private user text", f.root.string()});
    atomicWrite(f.state / "installed.json", "malformed private ledger contents");
    check(report(store).at("installed").is_null(), "malformed ledger appeared empty");
    fs::remove(f.state / "installed.json");
    atomicWrite(f.root / "private-ledger", "private credential contents");
    fs::create_symlink(f.root / "private-ledger", f.state / "installed.json");
    partial = report(store, unverified, mirrors);
    check(partial.at("installed").is_null() &&
              partial.at("transactions") == beforeUnavailable.at("transactions"),
          "unsafe ledger bypassed safeguards or suppressed sanitized history");
    excludes(partial.dump(), {"private-ledger", "private credential contents", f.root.string()});
}
void diagnosticsProbeHistoryTests() {
    Fixture f;
    Store store(f.state, f.cache);
    const ProbeHistory empty{};
    const auto baseline = Json::parse(store.diagnostics({}, std::nullopt, empty));
    check(baseline.at("mirrorCheck").is_null() &&
              baseline.at("mirrorHistory") == Json{{"completedAt", nullptr}, {"recommendedRegion", nullptr}},
          "Missing persisted history invented a completed measurement");
    for (const auto region : {Region::China, Region::Global}) {
        const auto value = Json::parse(store.diagnostics({}, std::nullopt, {1797072000, region}));
        check(value.at("mirrorCheck").is_null() &&
                  value.at("mirrorHistory") ==
                      Json{{"completedAt", 1797072000},
                           {"recommendedRegion", region == Region::China ? "china" : "global"}},
              "Restart history must export without inventing live measurements");
    }
    for (const auto timestamp : {std::int64_t{-1}, std::int64_t{0}, std::int64_t{4102444801},
                                 std::numeric_limits<std::int64_t>::max()}) {
        const auto value = Json::parse(store.diagnostics({}, std::nullopt, {timestamp, Region::China}));
        check(value.at("mirrorHistory") == baseline.at("mirrorHistory"),
              "Untrusted timestamp or its ungrounded recommendation escaped "
              "sanitization");
    }
    for (const auto region : {Region::Auto, static_cast<Region>(999)}) {
        const auto value = Json::parse(store.diagnostics({}, std::nullopt, {1797072000, region}));
        check(value.at("mirrorHistory").at("completedAt") == 1797072000 &&
                  value.at("mirrorHistory").at("recommendedRegion").is_null(),
              "Unallowlisted recommendation enum exported");
    }
    MirrorCheck mirrors{
        "vlc", Region::Auto, {{"https://user:password@private.example/secret-token", true, 40, 1000}}};
    const auto withHistory = Json::parse(store.diagnostics({}, mirrors, {1797072000, Region::Global}));
    const auto without = Json::parse(store.diagnostics({}, mirrors));
    check(withHistory.at("mirrorCheck") == without.at("mirrorCheck"),
          "Persisted summary changed legacy mirrorCheck measurements");
    excludes(withHistory.dump(), {"password", "private.example", "secret-token", f.root.string()});
}
void diagnosticsVerificationTests() {
    Fixture f;
    Store store(f.state, f.cache);
    const auto data = f.root / "signed-catalog";
    safeDir(data);
    auto source = Json::parse(read(fs::path(NH_CATALOG_DIR) / "sample-catalog.json"));
    const auto bytes = source.dump();
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> generator(
        EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), EVP_PKEY_CTX_free);
    EVP_PKEY* raw = nullptr;
    check(generator && EVP_PKEY_keygen_init(generator.get()) == 1 &&
              EVP_PKEY_keygen(generator.get(), &raw) == 1, "diagnostics signing key generation failed");
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(raw, EVP_PKEY_free);
    catalog_detail::PublicKey pub{};
    std::size_t keySize = pub.size();
    check(EVP_PKEY_get_raw_public_key(key.get(), pub.data(), &keySize) == 1 && keySize == pub.size(),
          "diagnostics public key extraction failed");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> signer(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::string signature(64, '\0');
    std::size_t signatureSize = signature.size();
    check(signer && EVP_DigestSignInit(signer.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
              EVP_DigestSign(signer.get(), reinterpret_cast<unsigned char*>(signature.data()), &signatureSize,
                             reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1 &&
              signatureSize == 64, "diagnostics catalog signing failed");
    atomicWrite(data / "sample-catalog.json", bytes);
    atomicWrite(data / "sample-catalog.json.sig", signature);
    using namespace std::chrono;
    const auto now = sys_days{year{2026} / 12 / 12} + hours{12};
    auto catalog = catalog_detail::load(data, f.root / "catalog-state", pub, now);
    const auto identity = report(store, catalog).at("catalog");
    check(identity.at("catalogVersion") == source.at("catalogVersion") &&
              identity.at("sha256") == digest(bytes) &&
              identity.at("keyId") == digest(std::string(reinterpret_cast<const char*>(pub.data()), pub.size())),
          "verified identity differs from exact bytes / actual signing key");
    // Validation alone and an edited copy cannot retain an authenticated identity.
    check(report(store, catalog_detail::validateBytes(bytes, now)).at("catalog").at("keyId").is_null(),
          "semantic validation claimed cryptographic authentication");
    auto copy = catalog;
    ++copy.version;
    check(report(store, copy).at("catalog").at("catalogVersion").is_null(), "edited version retained receipt");
    copy = catalog;
    copy.apps.front().publisher = "private publisher token";
    check(report(store, copy).at("catalog").at("sha256").is_null(), "edited content retained receipt");
    check(report(store, catalog).at("catalog") == identity, "copy mutation damaged original receipt");
    signature.front() ^= 1;
    atomicWrite(data / "sample-catalog.json.sig", signature);
    rejects([&] { (void)catalog_detail::load(data, f.root / "invalid-catalog-state", pub, now); },
            "bad catalog signature accepted");
    auto bundled = catalog_detail::load(NH_CATALOG_DIR, f.root / "bundled-state", catalog_detail::trustAnchor, now);
    check(report(store, bundled).at("catalog").at("keyId") ==
              digest(std::string(reinterpret_cast<const char*>(catalog_detail::trustAnchor.data()), 32)),
          "embedded trust-anchor identity incorrect");
    atomicWrite(f.state / "installed.json", "corrupt private ledger");
    const auto partial = report(store, catalog);
    check(partial.at("installed").is_null() && partial.at("catalog") == identity,
          "unavailable installed manifest suppressed verified catalog identity");
}
void diagnosticsJobHistoryTests() {
    Fixture f;
    auto seam = hooks();
    const auto execute = seam.execute;
    seam.execute = [&, execute](const auto& args, auto stop, bool detached) {
        if (f.failBuild)
            throw std::runtime_error("https://user:credential@private.example/10.0.0.1 /private/path user text");
        execute(args, stop, detached);
    };
    setTestHooks(seam);
    {
        Store store(f.state, f.cache), observer(f.state, f.cache);
        installVersion(store, f, "1.0.0");
        f.failBuild = true;
        store.install(f.app("vlc", "2.0.0"), Region::Global);
        check(wait(store, "vlc").state == TaskState::Paused, "failed upgrade not paused");
        f.failBuild = false;
        f.block = true;
        store.install(f.app("gimp", "3.0.0"), Region::China);
        until([&] { return f.fetches >= 3; });
        store.cancel("gimp");
        check(wait(store, "gimp").state == TaskState::Cancelled, "cancelled install not final");
        f.block = false;
        installVersion(store, f, "2.0.0");
        store.restorePrevious("vlc");
        store.uninstall("vlc");
        const auto value = report(observer);
        check(value.at("installed").empty(), "observer has stale installed manifest");
        const auto history = value.at("transactions");
        check(history.size() == 6, "production operations missing or duplicated in history");
        const std::vector<std::string> operations{"install", "upgrade", "install", "upgrade", "restore", "uninstall"};
        const std::vector<std::string> outcomes{"succeeded", "failed", "cancelled", "succeeded", "succeeded", "succeeded"};
        for (std::size_t i = 0; i < history.size(); ++i) {
            check(history[i].size() == 5 && history[i].at("operation") == operations[i] &&
                      history[i].at("outcome") == outcomes[i] && history[i].at("timestamp").is_number_integer(),
                  "structured production history wrong");
        }
        excludes(value.dump(), {"credential", "private.example", "10.0.0.1", "/private/path", "user text"});
        check(report(store).at("transactions") == history, "same-store history inconsistent");
    }
    Store restarted(f.state, f.cache);
    check(report(restarted).at("transactions").size() == 6, "transaction history lost across restart");
    pid_t children[2];
    int index = 0;
    for (auto& child : children) {
        const auto id = index++ == 0 ? "gimp" : "inkscape";
        child = fork();
        check(child >= 0, "diagnostics child fork failed");
        if (!child) {
            try {
                Store external(f.state, f.cache);
                installVersion(external, f, "1.0.0", id);
                _exit(0);
            } catch (...) { _exit(4); }
        }
    }
    for (auto child : children) {
        int result{};
        check(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 0,
              "external diagnostics install failed");
    }
    const auto observed = report(restarted);
    check(observed.at("installed").size() == 2 && observed.at("transactions").size() == 8,
          "cross-process manifest/history update lost");
    // Retention is exercised through actual transactions, not an export-only hook.
    for (int i = 0; i < 68; ++i)
        restarted.uninstall("vlc");
    const auto history = report(restarted).at("transactions");
    check(history.size() == 64 && history.front().at("operation") == "uninstall",
          "transaction retention is not bounded to recent records");
    check(fs::file_size(f.state / "diagnostic-history.json") < 64 * 1024, "history file unbounded");
}
void diagnosticsCrashAndIoTests() {
    for (const auto* stage : {"manifest-renamed", "manifest-written"}) {
        Fixture f;
        std::string firstRoot, secondRoot;
        Json second;
        {
            Store setup(f.state, f.cache);
            installVersion(setup, f, "1.0.0");
            firstRoot = manifest(f.state).at("apps").at("vlc").at("root").get<std::string>();
            installVersion(setup, f, "2.0.0");
            second = manifest(f.state).at("apps").at("vlc");
            secondRoot = second.at("root").get<std::string>();
        }
        Store live(f.state, f.cache);
        const auto baseline = report(live).at("transactions");
        const auto baselineHistoryBytes = read(f.state / "diagnostic-history.json");
        check(baseline.size() == 2, "diagnostics crash baseline history missing");
        f.crashStage = stage;
        auto child = fork();
        check(child >= 0, "diagnostics crash fork failed");
        if (!child) {
            Store store(f.state, f.cache);
            installVersion(store, f, "3.0.0");
            _exit(5);
        }
        int result{};
        check(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 77,
              "diagnostics commit crash checkpoint missing");
        f.crashStage.clear();
        // Only raw readers run here: diagnostics must be the first recovery trigger.
        const auto committedBytes = read(f.state / "installed.json");
        const auto committed = manifest(f.state);
        const auto& current = committed.at("apps").at("vlc");
        second.erase("previous");
        check(current.at("version") == "3.0.0" && current.at("previous") == second &&
                  current.at("previous").at("root") == secondRoot,
              "crashed upgrade did not commit current and fallback versions");
        const auto thirdRoot = current.at("root").get<std::string>();
        const auto journal = Json::parse(read(f.state / "transaction.json"));
        check(journal.size() == 5 && journal.at("id") == "vlc" &&
                  journal.at("transaction") == committed.at("transaction") &&
                  journal.at("previousRoot") == secondRoot &&
                  journal.at("desktop") == desktopEntry("vlc", secondRoot) &&
                  journal.at("diagnostic").at("operation") == "upgrade" &&
                  journal.at("diagnostic").at("outcome") == "succeeded" &&
                  journal.at("diagnostic").at("version") == "3.0.0",
              "crash did not leave a committed upgrade journal");
        check(fs::is_symlink(fs::symlink_status(firstRoot)) &&
                  fs::is_symlink(fs::symlink_status(secondRoot)) &&
                  fs::is_symlink(fs::symlink_status(thirdRoot)) &&
                  read(f.state / "diagnostic-history.json") == baselineHistoryBytes,
              "crash did not preserve obsolete root and pending diagnostic event");
        const auto value = report(live);
        const auto history = value.at("transactions");
        check(value.at("installed") == Json::array({Json{{"appId", "vlc"}, {"version", "3.0.0"},
                                                       {"previousVersion", "2.0.0"}}}) &&
                  history.size() == 3 && Json::array({history[0], history[1]}) == baseline &&
                  history[2].at("appId") == "vlc" && history[2].at("operation") == "upgrade" &&
                  history[2].at("outcome") == "succeeded" && history[2].at("version") == "3.0.0",
              "live diagnostics lost committed versions or duplicated upgrade history");
        const auto historyBytes = read(f.state / "diagnostic-history.json");
        for (int repeat = 0; repeat < 3; ++repeat) {
            const auto repeated = repeat == 0 ? value : report(live);
            check(repeated.at("installed") == value.at("installed") &&
                      repeated.at("transactions") == history &&
                      read(f.state / "diagnostic-history.json") == historyBytes,
                  "repeated diagnostics changed recovered state or history");
            check(!fs::exists(f.state / "transaction.json") &&
                      !fs::exists(fs::symlink_status(firstRoot)) &&
                      read(f.state / "installed.json") == committedBytes && manifest(f.state) == committed,
                  "diagnostics recovery left journal, obsolete root, or changed committed manifest");
            exactRoots(f);
        }
    }
    Fixture f;
    Store store(f.state, f.cache);
    atomicWrite(f.root / "secret-history", "private text");
    fs::create_symlink(f.root / "secret-history", f.state / "diagnostic-history.json");
    installVersion(store, f, "1.0.0");
    installVersion(store, f, "2.0.0");
    store.restorePrevious("vlc");
    store.uninstall("vlc");
    f.failBuild = true;
    store.install(f.app(), Region::Auto);
    check(wait(store, "vlc").state == TaskState::Paused, "logging failure changed failed task result");
    f.failBuild = false;
    check(store.installed().empty() && read(f.root / "secret-history") == "private text",
          "diagnostic recording failure broke committed operation or followed symlink");
    check(report(store).at("transactions").empty(), "unsafe history data exported");
    fs::remove(f.state / "diagnostic-history.json");
    // Even structured-looking attacker metadata is reprojected, never dumped.
    auto item = Json{{"appId", "vlc"}, {"operation", "install"}, {"outcome", "failed"},
        {"timestamp", 1000}, {"version", "ABCDEF0123456789"}, {"transaction", "123-456-0"},
        {"error", "https://credential@private.example/private/path"}};
    auto unknown = item;
    unknown["appId"] = "private-app-token";
    atomicWrite(f.state / "diagnostic-history.json",
                Json{{"schemaVersion", 1}, {"records", Json::array({item, unknown})}}.dump());
    const auto value = report(store);
    check(value.at("transactions").size() == 1 && value.at("transactions")[0].at("version").is_null(),
          "history token/version or unknown app not filtered");
    excludes(value.dump(), {"ABCDEF0123456789", "private-app-token", "credential", "private.example", "/private/path"});
    atomicWrite(f.state / "diagnostic-history.json", "malformed private user text");
    check(report(store).at("transactions").empty(), "corrupt diagnostic history broke export");
    installVersion(store, f, "3.0.0");
    check(report(store).at("transactions").size() == 1, "history did not resume after corrupt metadata");
}
void storeDiagnosticsTests() {
    diagnosticsContentTests();
    diagnosticsProbeHistoryTests();
    diagnosticsVerificationTests();
    diagnosticsJobHistoryTests();
    diagnosticsCrashAndIoTests();
}
