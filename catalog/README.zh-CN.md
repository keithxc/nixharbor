# 签名目录与来源说明

`sample-catalog.json` 是 UTF-8、LF 结尾的审核目录。第 4 版（`catalogVersion`）包含十二个应用，
每个应用都有 x86_64-linux 和 aarch64-linux 两个条目。
`sample-catalog.json.sig` 是 OpenSSL EVP Ed25519 对文件**原始完整字节**
产生的 64 字节分离签名，不是 JSON 规范化后的签名。信任锚编译在
`src/core/catalog_internal.h`；`signing-public.pem` 仅供人工核对。
第 4 版沿用第 3 版的 Ed25519 签名密钥。私钥目录权限 0700、文件 0600；私钥不进入源码、
日志、证据、安装包或其他输出。运行时没有外部信任锚或时钟覆盖开关。

## 产物与测量含义

微信使用 `verified-deb-wrap`，`sha256` 和 `size` 对应实际厂商 deb：

| 架构 | 精确字节数 | SHA-256 |
| --- | ---: | --- |
| x86_64-linux | 231889724 | d5b21c6e21186a58b2c2fd41712a4ef90f9452735931a6b8500e85c5b0913b0b |
| aarch64-linux | 211831284 | b9ee12ba417ff68840d57020ef7014abb23c7b4f4c00ce807672b100c90bc853 |

2026-12-11 协调者核验了厂商下载及两种交付地址的相同字节；本轮重新计算
两份缓存厂商 deb 的摘要和长度，
并核对固定 Nixpkgs `pkgs/by-name/we/wechat/sources.json` 中的 Linux SRI。
`global` 使用 `dldir1v6.qq.com`，`cn` 使用 `dldir1.qq.com`，均为
`/weixin/Universal/Linux/WeChatLinux_{x86_64,arm64}.deb`。
它们是相同字节的厂商替代交付地址。文件名可变，因此每次下载仍须严格检查
签名元数据中的摘要和字节数，更新后的不同字节不能沿用旧目录。

其余十一款应用使用 `nixpkgs-attr`。双架构条目中的
摘要和大小对应**同一份 Nixpkgs 配方原文**，不是 deb、源码归档、Nix closure、
总下载量或安装大小。配方的相对 import、补丁、依赖及后续厂商下载由固定
revision 的 Nixpkgs 负责；客户端不能将配方文件直接作为安装脚本执行。
VLC 播放器标为 `GPL-2.0-or-later`；libVLC 的 LGPL 不代表播放器许可。

后端固定使用 `recipe-revision.txt` 中的 `f13cc2263db2091fb4650f8029eb334455cbde33`。
[配方白名单](../recipes/catalog-policy.nix)列出十二款应用各自的属性和路径。
pk4 已用实际安装配方实例化全部 24 个 derivation，逐项比对版本、平台、启动程序和许可证。

| 新增应用 | 固定属性 | 版本 | 启动程序 |
| --- | --- | --- | --- |
| Firefox | `firefox` | 161.0.1 | `firefox` |
| LibreOffice | `libreoffice` | 26.8.3.1 | `libreoffice` |
| VSCodium | `vscodium` | 1.143.17232 | `codium` |
| OBS Studio | `obs-studio` | 33.0.3 | `obs` |
| Audacity | `audacity` | 4.0.0 | `audacity` |
| Thunderbird | `thunderbird` | 161.0 | `thunderbird` |

## 候选镜像和来源范围

原有六份配方于 2026-12-11 核对了 GitHub blob、字节数及候选镜像的 SHA-256。
新增六份配方于 2026-12-12 在 mm4 从 GitHub 原文和国内候选 CDN 分别下载，两个 URL 的响应均与锁定树中的原始字节逐项相同。
`source-provenance.json` 记录测量对象、日期、字节数及摘要。国内运营商的可达性与下载速度仍待实网验收。

`lastVerifiedDate` 表示对应测量对象的核验日期。QQ 厂商二进制尚未在本轮
下载验收，因此仍使用配方；其来源元数据不冒充实测二进制。微信和 QQ
均要求同意厂商条款；NixHarbor 未宣称闭源二进制再分发权。
没有执行实际 Nix 安装、NixOS KDE 启动、登录、输入法、文件传输或大陆
网络验收，双架构目录声明不等同于双架构构建和运行验收。

## 三种配方及安全边界

校验器支持 `nixpkgs-attr`、`verified-deb-wrap`、`verified-appimage-wrap`。
配方来源严格限定为编译的 revision 和 app 对应路径，以及上述 GitHub/候选
镜像两种精确 URL。微信两种 wrapper 仅允许上述两个厂商主机、固定 Linux
目录和匹配架构的 `WeChatLinux_{x86_64,arm64}.{deb,AppImage}` 精确路径。
QQ deb 仅允许 pin 中 `qqdl.gtimg.cn` 的已审计发行路径及匹配架构；
QQ AppImage 来源尚未审计，当前拒绝。
任何 wrapper 都必须有经过签名的非零 SHA-256、正整数字节数和架构，下载后
还要检查实际字节。AppImage 目前只覆盖来源规则与签名元数据验证；没有
经过下载核验的 AppImage 发布条目。允许路径不代表该 URL 已完成实物验收。
目录不能携带任意命令、脚本、可执行路径、Nix 表达式或 attribute 字段。

`schema.json` 是 Draft 2020-12 结构约束，按 app、配方和架构限制来源。
C++ 另外强制真实日期、有效期不超过 366 天、核验日不晚于签发日、
无重复 JSON key、无未知字段和安全 URL。搜索支持中文原文、英文 ASCII
大小写忽略、别名与分类，不做拼音推断。

签名及全部内容通过后，读取者在 stateDir 的 `catalog.lock` 上取得 flock；
`catalog-state.json` 保存最大版本、该版本完整内容 SHA-256 和最后接受时间。
禁止版本倒退、同版本不同内容、时钟倒退；损坏或不安全的状态拒绝加载。
临时写入、fsync、原子 rename、目录 fsync 完成才返回成功。状态目录应位于
支持 flock 与原子 rename 的本机文件系统。删除用户状态或系统时钟及用户账号
遭控制不在机制保护范围内。目录离线到期后也拒绝加载，需签发新版本。

## 验证

`tests/test_catalog.cpp` 链接 OpenSSL Crypto 和 nlohmann_json，运行时必须
设置 `MYGIT_TESTS_DIR`，可传源码 catalog 目录为第一个参数。所有测试数据
放在该目录独立临时子目录，不调用真实 Nix 或安装软件。测试用临时 Ed25519
密钥覆盖三类配方、双架构、替代厂商地址、签名篡改、未知可执行字段、来源
错配、过期、回滚、同版本替换、状态保护、并发与搜索。
内置样本使用编译信任锚在签名签发时刻以及到期前后以受控时钟核验；
合成样本使用固定测试时间，避免测试随现实日期过期而失效。
生产 `loadCatalog` 始终使用系统时钟，未放宽离线过期保护。

## 离线目录维护工具

`nixharbor-catalog-tool` 是 C++20 离线工具，与客户端共用严格内容校验器，
不访问网络、不调用 Nix、不操作 profile、不发布目录，也不读写运行时防回滚状态。
第 4 版目录及其分离签名已使用编译信任锚核验。
构建只需 core 依赖，不需要 Qt；完整英文说明见 [README.md](README.md)。

在源码目录先解析输出路径，再构建：

```sh
build_paths=$(python3 ../tools/build-paths.py --project nixharbor --task sprint-dec12-w11 --platform macos-arm64 --shell --create) || exit 1
eval "$build_paths"
cmake -S . -B "$MYGIT_WORK_DIR/catalog-tool.noindex" -DNIXHARBOR_BUILD_UI=OFF
cmake --build "$MYGIT_WORK_DIR/catalog-tool.noindex" --target nixharbor-catalog-tool test_catalog_tool
ctest --test-dir "$MYGIT_WORK_DIR/catalog-tool.noindex" -R '^test_catalog_tool$' --output-on-failure
tool="$MYGIT_WORK_DIR/catalog-tool.noindex/nixharbor-catalog-tool"
```

其他主机应换成实际 platform；依赖通过已有工具链或 `CMAKE_PREFIX_PATH` 提供。
验证随附目录使用内置公钥，签名先于 JSON 解析验证：

```sh
"$tool" verify --catalog catalog/sample-catalog.json \
  --signature catalog/sample-catalog.json.sig --now 2026-12-12T12:00:00Z
```

`--public-key PEM` 仅为此工具选择外部 Ed25519 公钥，输出标明
`external-tool-only`，不能更换客户端信任锚。工具验证不会推进已接受版本，
也不代表通过了某位用户的防回滚及同版本替换检查；客户端仍自行实施这些检查。

在解析后的测试目录生成临时本地密钥并签名：

```sh
mkdir -p "$MYGIT_TESTS_DIR/catalog-tool-keys"
chmod 700 "$MYGIT_TESTS_DIR/catalog-tool-keys"
keys="$MYGIT_TESTS_DIR/catalog-tool-keys"
"$tool" keygen --local-test --private-key "$keys/private.pem" --public-key "$keys/public.pem"
"$tool" sign --catalog catalog/sample-catalog.json --private-key "$keys/private.pem" \
  --output "$keys/test-catalog.sig" --now 2026-12-12T12:00:00Z
"$tool" verify --catalog catalog/sample-catalog.json --signature "$keys/test-catalog.sig" \
  --public-key "$keys/public.pem" --now 2026-12-12T12:00:00Z
```

`keygen` 必须传 `--local-test`，不安装公钥。本地密钥签发的目录不能通过内置
信任锚验证。私钥必须在 Git 仓库外、当前用户所有的 0700 目录内，文件必须为
当前用户所有的 0600 普通文件且只有一个硬链接。不打印密钥内容；私钥不得进入
日志、证据、安装包或提交。加密 PEM 私钥会直接拒绝，不交互索取密码。
`sign` 先用共用校验器验证内容，再对原始完整字节签名，不格式化 JSON。
相同输入与密钥产生相同的 64 字节原始分离签名。

所有输出均独占创建并 fsync，拒绝覆盖、输出符号链接、带符号链接的父路径及
不存在的父目录。调用者须先创建目录。两个密钥文件不是单个文件系统事务；
第二个写入失败时，第一个已安全创建的文件会保留，请先检查，再选择新文件名
重试。工具不会覆盖或自动删除已有密钥。

审核两个未签名候选目录：

```sh
"$tool" diff --old /absolute/path/to/old.json --new /absolute/path/to/candidate.json \
  --now 2026-12-12T12:00:00Z
```

`diff` 对两份内容实施共用严格校验，但不验证签名，JSON 明确标记
`authenticated: false`。输出按 appId 和 artifact 架构键组织的确定性 RFC 6902
操作，以及两边的完整字节摘要与目录版本。应用或架构条目重排不产生语义差异，
别名和来源列表顺序的变化仍显示。签名前应逐项审核版本、有效期、大小、摘要、
来源、同意条款与分发条件。

`--now` 只接受 `YYYY-MM-DDTHH:MM:SSZ` UTC 格式，默认使用实际系统时间。
固定该参数可重复历史核验，不改变客户端时钟或过期规则。外部公钥和受控时间
只属于工具；客户端继续使用编译公钥及真实时钟。成功返回 0（有差异也算成功），
失败在 stderr 报错并返回 1。测试覆盖本地签名、原始字节篡改、错误签名长度、
严格字段/重复键、过期、确定性差异、信任隔离及密钥/输出路径安全。
