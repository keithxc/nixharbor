# 栖港 · NixHarbor 0.1.0

NixHarbor is a native graphical app store prototype for NixOS. Search for an app in English or 简体中文, choose a download region independently of the interface language, and manage installations for the current user. The catalog includes VLC, WeChat (微信), QQ, GIMP, Inkscape and Alacritty.

栖港提供中英文搜索、按类别浏览和当前用户的应用管理。在设置中可以单独选择界面语言和下载来源。应用目录附带签名，下载内容按目录记录的字节数和 SHA-256 校验。产品计划和实机验收标准见[中文产品计划书](docs/PRODUCT_PLAN.zh-CN.md)。

## Build and test

Use a C++20 compiler, CMake, Qt 6 Widgets, OpenSSL, libcurl and nlohmann/json. The core library has no Qt dependency. On mm4 and pk4, resolve the checkout's external build paths first. Run the following commands from the project directory.

```sh
build_paths=$(python3 ../tools/build-paths.py --project nixharbor --task sprint-dec12-w9 --shell) || exit 1
eval "$build_paths"
mkdir -p "$MYGIT_WORK_DIR" "$MYGIT_TESTS_DIR/tmp" "$MYGIT_CACHE_DIR" "$MYGIT_EVIDENCE_DIR/screenshots"
export TMPDIR="$MYGIT_TESTS_DIR/tmp"
export CLANG_MODULE_CACHE_PATH="$MYGIT_CACHE_DIR/clang"
cmake -S . -B "$MYGIT_WORK_DIR/cmake.noindex" -DCMAKE_BUILD_TYPE=Release
cmake --build "$MYGIT_WORK_DIR/cmake.noindex" --parallel
ctest --test-dir "$MYGIT_WORK_DIR/cmake.noindex" --output-on-failure
```

For an instrumented build, configure a separate directory and run the same tests:

```sh
cmake -S . -B "$MYGIT_WORK_DIR/asan-build" -DCMAKE_BUILD_TYPE=Debug \
  -DNIXHARBOR_SANITIZERS=ON -DMYGIT_TESTS_DIR="$MYGIT_TESTS_DIR/asan" \
  -DMYGIT_EVIDENCE_DIR="$MYGIT_EVIDENCE_DIR/asan"
cmake --build "$MYGIT_WORK_DIR/asan-build" --parallel
ctest --test-dir "$MYGIT_WORK_DIR/asan-build" --output-on-failure
```

Settings includes a persistent appearance preference. Automatic follows the system, and Light or Dark selects an explicit theme. The offscreen Qt tests exercise both themes in English and Simplified Chinese.

The native app targets NixOS Linux. macOS supports browsing, interface development and offscreen tests. The Linux install workflow requires Nix with flakes and the new command interface. The tests exercise transfer failures on loopback and install transactions in an isolated user environment.

Run the native executable from the build directory:

```sh
"$MYGIT_WORK_DIR/cmake.noindex/nixharbor"
```

## Catalog and storage

The [catalog tool guide](catalog/README.md) covers offline verification, local test keys, signing and catalog diffs.

The signed catalog covers `x86_64-linux` and `aarch64-linux`. For WeChat, the recorded size and digest cover the complete Tencent deb. For the other five entries they cover the package expression from a pinned Nixpkgs tree. Nix checks its own packages and dependencies during realization. The download-space check and mirror speed test apply to the payload listed in the catalog. Nix store growth and build scratch can require additional space. See the [catalog provenance](catalog/README.zh-CN.md) and [built-in recipes](recipes/README.zh-CN.md).

Each successful installation gets its own Nix GC root. The store publishes the per-user launcher and `installed.json` through a recoverable transaction. Uninstall keeps personal data by default. The optional cleanup removes the known configuration and cache directories for that app.

## Phase 1 acceptance

The release remains a prototype. Acceptance on a clean x86_64 KDE desktop includes launching the apps after reboot, opening a local video from the file manager, and logging in to WeChat and QQ to send Chinese text and a file. The network acceptance plan calls for cold installs and updates on two mainland ISPs and one overseas connection.
