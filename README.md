# 栖港 · NixHarbor 0.1.0

NixHarbor is a native graphical app store prototype for NixOS. Search for an app in English or 简体中文, choose a download region independently of the interface language, and manage installations for the current user. The signed catalog contains twelve Linux desktop apps.

栖港提供中英文搜索、按类别浏览和当前用户的应用管理。在设置中可以单独选择界面语言和下载来源。应用目录附带签名，下载内容按目录记录的字节数和 SHA-256 校验。产品计划和实机验收标准见[中文产品计划书](docs/PRODUCT_PLAN.zh-CN.md)。

| Category | Apps |
| --- | --- |
| Communication | WeChat (微信), QQ, Thunderbird |
| Media | VLC, OBS Studio, Audacity |
| Graphics | GIMP, Inkscape |
| Utilities | Alacritty |
| Internet | Firefox |
| Office | LibreOffice |
| Development | VSCodium |

In **My Apps**, choose **Update All** when several apps have updates. The queue updates one app at a time and continues after a download failure. After an upgrade, choose **Restore previous version** to switch the launcher back to the previous installation. Personal files and settings stay in place.

在**我的应用**中点击**全部更新**，即可按顺序更新有新版本的应用。某款应用下载失败时，队列会继续处理其余应用。更新成功后可以选择**恢复上一版本**，保留个人文件和设置。

## Build and test

Use a C++20 compiler, CMake, Qt 6 Widgets, OpenSSL, libcurl and nlohmann/json. The core library has no Qt dependency. On mm4 and pk4, resolve the checkout's external build paths first. Run the following commands from the project directory.

```sh
build_paths=$(python3 ../tools/build-paths.py --project nixharbor --task sprint-dec12-w11 --shell) || exit 1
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

To build and test the Qt-free library and catalog CLI, use a separate build directory:

```sh
cmake -S . -B "$MYGIT_WORK_DIR/core.noindex" -DCMAKE_BUILD_TYPE=Release \
  -DNIXHARBOR_BUILD_UI=OFF -DMYGIT_TESTS_DIR="$MYGIT_TESTS_DIR/core"
cmake --build "$MYGIT_WORK_DIR/core.noindex" --parallel
ctest --test-dir "$MYGIT_WORK_DIR/core.noindex" --output-on-failure
```

Settings includes a persistent appearance preference. Automatic follows the system, and Light or Dark selects an explicit theme. The offscreen Qt tests exercise both themes in English and Simplified Chinese.

The native app targets NixOS Linux. macOS supports browsing, interface development and offscreen tests. The Linux install workflow requires Nix with flakes and the new command interface. The tests exercise transfer failures on loopback and install transactions in an isolated user environment.

Run the native executable from the build directory:

```sh
"$MYGIT_WORK_DIR/cmake.noindex/nixharbor"
```

## Catalog and storage

The [catalog tool guide](catalog/README.md) covers offline verification, local test keys, signing and catalog diffs.

The signed catalog covers `x86_64-linux` and `aarch64-linux`. For WeChat, the recorded size and digest cover the complete Tencent deb. For the other eleven entries they cover the package expression from a pinned Nixpkgs tree. Nix checks its own packages and dependencies during realization. The download-space check and mirror speed test apply to the payload listed in the catalog. Nix store growth and build scratch can require additional space. See the [catalog provenance](catalog/README.zh-CN.md) and [built-in recipes](recipes/README.zh-CN.md).

The per-user ledger retains the current installation and one previous version per app. Nix GC roots keep both available offline. Restore switches the launcher and ledger back to the retained version through a recoverable transaction and consumes that restore point. A failed update leaves the committed version available. Uninstall keeps personal data by default. For apps that offer optional cleanup, the confirmation identifies the settings and cache directories it removes.

## Linux packaging and catalog checks

The Linux flake installs the Qt storefront, bilingual desktop entry, scalable hicolor icon and AppStream metadata. The package build runs `desktop-file-validate` and the AppStream validator against the installed files. The screenshot references have matching PNGs in [docs/screenshots](docs/screenshots/). Public screenshot availability still requires publication.

To reproduce the catalog audit, use Python 3.9 or newer with `jsonschema` 4.18 or newer. The first command verifies the signed catalog with the embedded public key and checks its schema, twelve applications, twenty-four architecture records and provenance. The full evaluation also needs Nix, access to the pinned Nixpkgs tree and the two original vendor files named `wechat-x86_64.deb` and `wechat-aarch64.deb` in `$vendor_dir`. For a relocated store, pass its physical tree path with `--pinned-tree-dir`.

```sh
tool="$MYGIT_WORK_DIR/cmake.noindex/nixharbor-catalog-tool"
python3 tools/catalog-audit.py --catalog-tool "$tool"
python3 tools/catalog-audit.py --catalog-tool "$tool" --eval --vendor-dir "$vendor_dir"
ctest --test-dir "$MYGIT_WORK_DIR/cmake.noindex" -V -R '^test_(catalog|mirror|ui)$'
```

`test_catalog` exercises signature and rollback rejection with isolated persistent state. `test_ui` opens both publisher consent dialogs. `test_mirror` times regional fallback over loopback HTTP and verifies retry delays, exact-byte resume and cancellation during a shared download. It prints the timing for each scenario.

## Phase 1 acceptance

Wave 10B verified all 12 catalog recipes against the pinned Nixpkgs on pk4. Native Release and ASan/UBSan each passed all eight CTest cases on both mm4 and pk4. The packaged Linux storefront loaded the six signed catalog v3 entries in English and Simplified Chinese with both light and dark appearance.

The release remains a prototype. Acceptance on a clean x86_64 KDE desktop includes launching the apps after reboot, opening a local video from the file manager, and logging in to WeChat and QQ to send Chinese text and a file. The network acceptance plan calls for cold installs and updates on two mainland ISPs and one overseas connection.
