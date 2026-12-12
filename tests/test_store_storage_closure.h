#pragma once
void storeClosureTests() {
    Fixture f;
    const std::string a = "/nix/store/" + std::string(32, 'a') + "-active";
    const std::string b = "/nix/store/" + std::string(32, 'b') + "-other";
    const std::string c = "/nix/store/" + std::string(32, 'c') + "-previous";
    const std::string shared = "/nix/store/" + std::string(32, 'd') + "-shared";
    const auto active = f.state / "roots/vlc-active", other = f.state / "roots/gimp-active";
    const auto previous = f.state / "roots/vlc-previous";
    safeDir(f.state / "roots");
    fs::create_symlink(a, active);
    fs::create_symlink(b, other);
    fs::create_symlink(c, previous);
    const auto ledger = Json{{"schema", 2}, {"transaction", ""}, {"apps", {
        {"vlc", {{"version", "2"}, {"root", active.string()}, {"recipe", "nixpkgs-attr"},
                  {"previous", {{"version", "1"}, {"root", previous.string()}, {"recipe", "nixpkgs-attr"}}}}},
        {"gimp", {{"version", "1"}, {"root", other.string()}, {"recipe", "nixpkgs-attr"}}}}}};
    atomicWrite(f.state / "installed.json", ledger.dump(2));
    const auto executable = f.root / "nix-accounting";
    auto h = hooks();
    h.nixExecutable = [=] { return executable.string(); };
    setTestHooks(h);
    const auto currentFile = f.root / "closure-current.json", priorFile = f.root / "closure-prior.json";
    const auto infoFile = f.root / "closure-info.json", modeFile = f.root / "closure-mode";
    // Nix sandboxes expose their shell through PATH; neither /bin/sh nor /bin/cat is required.
    std::string shell;
    std::istringstream search(getenv("PATH") ? getenv("PATH") : "");
    std::string directory;
    while (std::getline(search, directory, ':')) {
        const auto candidate = fs::path(directory) / "sh";
        std::error_code error;
        if (!candidate.is_absolute() || access(candidate.c_str(), X_OK)) continue;
        const auto resolved = fs::canonical(candidate, error).string();
        if (!error && resolved.find_first_of(" \t\r\n") == std::string::npos) {
            shell = resolved;
            break;
        }
    }
    if (shell.empty() && !access("/bin/sh", X_OK)) shell = "/bin/sh";
    check(!shell.empty(), "POSIX shell unavailable for closure fixture");
    const auto slowFifo = f.root / "closure-slow";
    check(::mkfifo(slowFifo.c_str(), 0600) == 0, "closure timeout fixture FIFO unavailable");
    atomicWrite(executable, "#!" + shell + "\n" +
        "base=${0%/*}\nmode=\nIFS= read -r mode < \"$base/closure-mode\" || [ -n \"$mode\" ] || exit 2\n" +
        "if [ \"$mode\" = fail ]; then exit 2; fi\n" +
        "if [ \"$mode\" = slow ]; then IFS= read -r unused < \"$base/closure-slow\"; exit 2; fi\n" +
        "emit() {\n  while IFS= read -r line || [ -n \"$line\" ]; do printf '%s\\n' \"$line\"; done < \"$1\"\n}\n" +
        "case \"$*\" in\n*'store info'*) emit \"$base/closure-info.json\";;\n*'" + a +
        "'*) emit \"$base/closure-current.json\";;\n*) emit \"$base/closure-prior.json\";;\nesac\n");
    chmod(executable.c_str(), 0700);
    atomicWrite(modeFile, "normal");
    auto script = [&](const std::string& current, const std::string& prior) {
        atomicWrite(currentFile, current);
        atomicWrite(priorFile, prior);
    };
    const auto current = Json{{a, {{"narSize", 1000}}}, {b, {{"narSize", 2000}}}, {shared, {{"narSize", 100}}}};
    const auto prior = Json{{c, {{"narSize", 300}}}, {shared, {{"narSize", 100}}}};
    script(current.dump(), prior.dump());
    Store store(f.state, f.cache);
    auto usage = store.storageUsage();
    check(usage.activeClosureBytes == 3100 && usage.previousClosureBytes == 300,
          "closure union or previous-exclusive NAR accounting incorrect");
    Json currentArray = Json::array(), priorArray = Json::array();
    for (const auto& [path, entry] : current.items()) currentArray.push_back(Json{{"path", path}, {"narSize", entry.at("narSize")}});
    for (const auto& [path, entry] : prior.items()) priorArray.push_back(Json{{"path", path}, {"narSize", entry.at("narSize")}});
    script(currentArray.dump(), priorArray.dump());
    check(store.storageUsage().activeClosureBytes == 3100, "array-form Nix accounting unsupported");
    script(Json{{a, {{"narSize", 1000}}}}.dump(), prior.dump());
    check(!store.storageUsage().activeClosureBytes, "incomplete Nix closure result accepted");
    script(current.dump(), Json{{c, {{"narSize", 300}}}, {shared, {{"narSize", 101}}}}.dump());
    check(!store.storageUsage().previousClosureBytes, "inconsistent shared NAR size accepted");
    script("[]", "[]");
    check(!store.storageUsage().activeClosureBytes, "missing Nix roots reported as zero");
    atomicWrite(modeFile, "fail");
    check(!store.storageUsage().activeClosureBytes, "Nix failure reported as zero");
    atomicWrite(modeFile, "normal");
    script(current.dump(), prior.dump());
    // Nix identifies the relocated store's physical directory before logical paths are queried.
    const auto relocated = f.root / "relocated";
    safeDir(relocated / "nix/store");
    for (const auto& [root, target] : std::vector<std::pair<fs::path, fs::path>>{{active, a}, {other, b}, {previous, c}}) {
        fs::remove(root);
        fs::create_symlink(relocated / "nix/store" / target.filename(), root);
    }
    for (const auto& prefix : {"local?root=", "local://?root="}) {
        atomicWrite(infoFile, Json{{"url", prefix + relocated.string()}}.dump());
        const auto result = store.storageUsage();
        check(result.activeClosureBytes == 3100 && result.previousClosureBytes == 300,
              "Nix-identified relocated closure accounting unsupported");
    }
    atomicWrite(infoFile, Json{{"url", "local?root=/unrelated"}}.dump());
    check(!store.storageUsage().activeClosureBytes, "unverified relocated store mapping accepted");
    atomicWrite(modeFile, "slow");
    const auto start = std::chrono::steady_clock::now();
    const auto slowUsage = store.storageUsage();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    check(!slowUsage.activeClosureBytes && elapsed >= std::chrono::seconds(2) && elapsed < std::chrono::seconds(5),
          "Nix accounting did not time out its blocked fixture within the expected bound");
}
