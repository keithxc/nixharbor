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
    atomicWrite(executable, "#!/bin/sh\nmode=$(/bin/cat '" + modeFile.string() + "')\n" +
        "if [ \"$mode\" = fail ]; then exit 2; fi\nif [ \"$mode\" = slow ]; then sleep 20; fi\n" +
        "case \"$*\" in\n*'store info'*) /bin/cat '" + infoFile.string() +
        "';;\n*'" + a + "'*) /bin/cat '" + currentFile.string() + "';;\n*) /bin/cat '" + priorFile.string() + "';;\nesac\n");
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
    check(!store.storageUsage().activeClosureBytes && std::chrono::steady_clock::now() - start < std::chrono::seconds(5),
          "Nix accounting time bound failed");
}
