# 栖港 · NixHarbor 0.1.0

NixHarbor is a native graphical app store prototype for NixOS. Search for an app in English or 简体中文, choose a download region independently of the interface language, and manage installations for the current user. The signed catalog contains twelve Linux desktop apps.

栖港提供中英文搜索、按类别浏览和当前用户的应用管理。在设置中可以单独选择界面语言和下载来源。应用目录附带签名，下载内容按目录记录的字节数和 SHA-256 校验。产品计划和实机验收标准见[中文产品计划书](docs/PRODUCT_PLAN.zh-CN.md)。

| Category | Apps |
| --- | --- |
| Communication | WeChat (微信), QQ, Thunderbird |
| Multimedia | VLC, OBS Studio, Audacity |
| Graphics | GIMP, Inkscape |
| Utilities | Alacritty |
| Internet | Firefox |
| Productivity | LibreOffice |
| Development | VSCodium |

In **My Apps**, choose **Update All** when several apps have updates. The queue updates one app at a time and continues after a download failure. After an upgrade, choose **Restore previous version** to switch the launcher back to the previous installation. Personal files and settings stay in place.

在**我的应用**中点击**全部更新**，即可按顺序更新有新版本的应用。某款应用下载失败时，队列会继续处理其余应用。更新成功后可以选择**恢复上一版本**，保留个人文件和设置。

## Search and machine migration · 搜索与迁移

**Discover** and **My Apps** filter as you type. Combine a category with an app ID, English or Chinese name, summary or keyword. The arrow keys move between category buttons. Resetting the filters returns to the full list for that page.

在**设置**或**我的应用**中可导出应用清单，在另一台机器上导入。预览会列出将安装、可升级、已安装和目录中不可用的应用。确认恢复后，目标机器从当前已验证的签名目录安装。专有应用需单独同意许可。

The same workflow is available with the Qt-free CLI. Copy the exported JSON to the destination machine, review the plan, then apply it.

```sh
nixharbor-cli export-bundle --output apps.json
nixharbor-cli plan-restore --bundle apps.json
nixharbor-cli restore-bundle --bundle apps.json --dry-run
nixharbor-cli restore-bundle --bundle apps.json --apply
```

The bundle records app IDs, the source catalog version and track, mirror preference, export time and source architecture. Packages and versions come from the destination's verified catalog. Existing current or newer versions are kept. Personal files, account details and paths stay on the source machine. Use `nixharbor-cli --help` for app selection and license consent.

## Storage and cleanup · 存储与清理

Open **Settings** to see how much space downloads, current apps and previous versions use. The app sizes use Nix archive bytes for the apps and their dependencies. A dependency shared with a current app counts toward current apps only. The local records show the sizes of the app manifest and its links separately.

- **Clear download cache** removes saved installers and unfinished downloads that are idle. Downloads and installers in use keep their files. The result shows the exact number of payload bytes removed.
- **Remove previous-version backups** asks for confirmation before removing restore points. Installed apps keep their launchers, settings and personal files. The result counts the local records and links removed. Nix can reclaim unused dependencies during a later garbage collection.

在**设置**中可以查看下载缓存、当前应用和旧版本备份各自的用量。**清理下载缓存**会跳过使用中的文件。确认**清理旧版本备份**后，这些版本将无法一键恢复，已安装的应用仍可打开，个人设置和文件会保留。

## Mirror recommendation and diagnostics · 镜像推荐与诊断

In **Settings**, select an app and choose **Test mirrors & recommend**. The store samples the signed catalog’s Mainland China and Global sources concurrently. It measures time to the first payload byte and average transfer speed for a sample of up to 64 KiB. A shared source or similar results can leave both regions equally suitable. **Apply recommendation** changes the download location. Replacing a manual choice requires confirmation.

**Export diagnostics** saves a local JSON file you can review and attach to an issue. It contains the verified catalog identity, installed and previous app versions, available disk space, up to 64 recent transaction outcomes and a summary of the last completed connection check. The last probe time and recommended region persist across restarts. The export omits usernames, paths, mirror URLs, credentials and raw error text.

打开**设置**，选择应用，点击**一键测速并推荐**即可比较两个地区的下载源。测速可以中止。选择**采用推荐地区**才会更改下载偏好。点击**导出诊断信息**可保存本地 JSON，查看上次测速时间和推荐地区。

## Build and test

Use a C++20 compiler, CMake, Qt 6 Widgets, ICU, OpenSSL, libcurl and nlohmann/json. The core library has no Qt dependency. In the mygit workspace, resolve the checkout's build paths first. Run the following commands from the project directory.

```sh
build_paths=$(python3 ../tools/build-paths.py --project nixharbor --task local-verification --shell --create) || exit 1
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

To build and test the Qt-free library and both command-line tools, use a separate build directory:

```sh
cmake -S . -B "$MYGIT_WORK_DIR/core.noindex" -DCMAKE_BUILD_TYPE=Release \
  -DNIXHARBOR_BUILD_UI=OFF -DMYGIT_TESTS_DIR="$MYGIT_TESTS_DIR/core"
cmake --build "$MYGIT_WORK_DIR/core.noindex" --parallel
ctest --test-dir "$MYGIT_WORK_DIR/core.noindex" --output-on-failure
```

Settings includes a persistent appearance preference. Automatic follows the system, and Light or Dark selects an explicit theme. The offscreen Qt tests exercise both themes in English and Simplified Chinese.

The native app targets NixOS Linux. macOS supports browsing, interface development and offscreen tests. The Linux install workflow requires Nix with flakes and the new command interface. The tests exercise transfer failures on loopback and install transactions in an isolated user environment.

`test_settings` checks storage, cleanup confirmations and mirror recommendations at 640 and 1120 logical pixels, at 100% and 135% display scale. A separate Linux integration test installs two small fixture apps in a private Nix store, holds a download open during cleanup and launches both apps afterwards. See the [real storage test instructions](tests/real_storage/README.md).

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

On x86_64 NixOS, Wave 12B verified the packaged storefront with all twelve signed catalog v4 entries in English and Simplified Chinese, in both light and dark appearance. All 24 app and architecture combinations instantiated against the pinned Nixpkgs. Per-user tests installed Alacritty 0.17.0 and upgraded VLC from 3.0.23 to 3.0.24. After a deliberately invalid upgrade, restoring VLC in My Apps reopened the previous version and preserved the test playlist and settings.

The release remains a prototype. Acceptance on a clean x86_64 KDE desktop includes launching the apps after reboot, opening a local video from the file manager, and logging in to WeChat and QQ to send Chinese text and a file. The network acceptance plan calls for cold installs and updates on two mainland ISPs and one overseas connection.
