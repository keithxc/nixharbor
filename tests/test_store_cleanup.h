// Included by test_store_history.h after the fixture helpers.
void applicationCleanupTests() {
    Fixture f;
    const std::map<std::string, std::string> executables{
        {"vlc", "vlc"}, {"wechat", "wechat"}, {"qq", "qq"}, {"gimp", "gimp"},
        {"inkscape", "inkscape"}, {"alacritty", "alacritty"}, {"firefox", "firefox"},
        {"libreoffice", "libreoffice"}, {"vscodium", "codium"}, {"obs-studio", "obs"},
        {"audacity", "audacity"}, {"thunderbird", "thunderbird"}};
    const std::map<std::string, std::string> originalCleanup{
        {"vlc", "vlc"}, {"wechat", "WeChat"}, {"qq", "QQ"}, {"gimp", "GIMP"},
        {"inkscape", "inkscape"}, {"alacritty", "alacritty"}};
    const std::vector<std::string> newData{
        "mozilla/firefox", "libreoffice", "VSCodium", "obs-studio", "audacity", "thunderbird"};
    Store store(f.state, f.cache);
    for (const auto& [id, bin] : executables) {
        check(spec(id).bin == bin, "fixed executable mapping incorrect");
        installVersion(store, f, "1.0.0", id);
        installVersion(store, f, "2.0.0", id);
        store.open(id);
        check(f.lastLaunch.front().ends_with("/bin/" + bin), "launch used catalog executable");
    }
    check(store.installed().size() == 12 && store.previousVersions().size() == 12,
          "expanded ledger rejected the twelve audited applications");
    exactRoots(f);
    for (const auto& base : {f.root / "config", f.root / "cache"}) {
        atomicWrite(base / "unrelated", "keep");
        for (const auto& [id, leaf] : originalCleanup)
            atomicWrite(base / leaf / "settings", "original app data");
        for (const auto& leaf : newData)
            atomicWrite(base / leaf / "settings", "new app data");
    }
    for (const auto& leaf : {".mozilla/firefox/profile", ".thunderbird/profile", "Documents/user-file"})
        atomicWrite(f.root / "home" / leaf, "personal");
    atomicWrite(f.root / "data/vlc/user-file", "personal");
    for (const auto& [id, bin] : executables)
        store.uninstall(id);
    for (const auto& base : {f.root / "config", f.root / "cache"}) {
        for (const auto& [id, leaf] : originalCleanup)
            check(read(base / leaf / "settings") == "original app data", "default uninstall removed data");
        for (const auto& leaf : newData)
            check(read(base / leaf / "settings") == "new app data", "default uninstall removed new app data");
    }
    // Explicit cleanup retains exactly the six original config/cache targets.
    // New apps without an explicit target succeed without touching personal data.
    for (const auto& [id, bin] : executables)
        store.uninstall(id, true);
    for (const auto& base : {f.root / "config", f.root / "cache"}) {
        check(read(base / "unrelated") == "keep", "cleanup removed unrelated data");
        for (const auto& [id, leaf] : originalCleanup)
            check(!fs::exists(base / leaf), "original explicit cleanup target changed");
        for (const auto& leaf : newData)
            check(read(base / leaf / "settings") == "new app data", "cleanup deleted unapproved new app data");
    }
    for (const auto& leaf : {".mozilla/firefox/profile", ".thunderbird/profile", "Documents/user-file"})
        check(read(f.root / "home" / leaf) == "personal", "cleanup deleted profiles or documents");
    check(read(f.root / "data/vlc/user-file") == "personal", "cleanup exceeded config/cache scope");
    exactRoots(f);
    // No-op cleanup neither inspects nor follows the new app's personal paths.
    fs::rename(f.root / "config/mozilla", f.root / "saved-mozilla");
    fs::create_directory_symlink(f.root / "saved-mozilla", f.root / "config/mozilla");
    store.uninstall("firefox", true);
    check(fs::is_symlink(f.root / "config/mozilla") &&
              read(f.root / "saved-mozilla/firefox/settings") == "new app data",
          "no-op cleanup followed or removed a profile symlink");
    setenv("XDG_CONFIG_HOME", "relative-unusable-config", 1);
    for (const auto& id : {"firefox", "libreoffice", "vscodium", "obs-studio", "audacity", "thunderbird"})
        cleanPersonal(id); // Missing cleanup target must return before resolving XDG paths.
    setenv("XDG_CONFIG_HOME", (f.root / "config").c_str(), 1);
    // Preflight both original targets before deleting either one.
    atomicWrite(f.root / "config/vlc/settings", "keep on refusal");
    atomicWrite(f.root / "outside/keep", "safe");
    fs::create_directory_symlink(f.root / "outside", f.root / "cache/vlc");
    rejects([&] { store.uninstall("vlc", true); }, "original cleanup followed symlink");
    check(read(f.root / "config/vlc/settings") == "keep on refusal" &&
              read(f.root / "outside/keep") == "safe", "cleanup partially deleted data before refusing symlink");
}
