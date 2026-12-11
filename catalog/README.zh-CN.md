# 签名目录与来源说明

`sample-catalog.json` 是 UTF-8、LF 结尾的审核目录。第 3 版（`catalogVersion`）包含六个应用，
每个应用都有 x86_64-linux 和 aarch64-linux 两个条目。
`sample-catalog.json.sig` 是 OpenSSL EVP Ed25519 对文件**原始完整字节**
产生的 64 字节分离签名，不是 JSON 规范化后的签名。信任锚编译在
`src/core/catalog_internal.h`；`signing-public.pem` 仅供人工核对。
本轮沿用现有外部 `MYGIT_WORK_DIR/catalog-signing/private.pem` 签名，
没有生成或更换密钥。私钥目录权限 0700、文件 0600；私钥不进入源码、
日志、证据、安装包或其他输出。运行时没有外部信任锚或时钟覆盖开关。

## 产物与测量含义

微信使用 `verified-deb-wrap`，`sha256` 和 `size` 对应实际厂商 deb：

| 架构 | 精确字节数 | SHA-256 |
| --- | ---: | --- |
| x86_64-linux | 231889724 | d5b21c6e21186a58b2c2fd41712a4ef90f9452735931a6b8500e85c5b0913b0b |
| aarch64-linux | 211831284 | b9ee12ba417ff68840d57020ef7014abb23c7b4f4c00ce807672b100c90bc853 |

2026-12-11 协调者核验了厂商下载及两种交付地址的相同字节；本轮重新计算
`MYGIT_TESTS_DIR/vendor-audit/wechat-{x86_64,aarch64}.deb` 的摘要和长度，
并核对固定 Nixpkgs `pkgs/by-name/we/wechat/sources.json` 中的 Linux SRI。
`global` 使用 `dldir1v6.qq.com`，`cn` 使用 `dldir1.qq.com`，均为
`/weixin/Universal/Linux/WeChatLinux_{x86_64,arm64}.deb`。
它们是相同字节的厂商替代交付地址。文件名可变，因此每次下载仍须严格检查
签名元数据中的摘要和字节数，更新后的不同字节不能沿用旧目录。

VLC、QQ、GIMP、Inkscape、Alacritty 使用 `nixpkgs-attr`。双架构条目中的
摘要和大小对应**同一份 Nixpkgs 配方原文**，不是 deb、源码归档、Nix closure、
总下载量或安装大小。配方的相对 import、补丁、依赖及后续厂商下载由固定
revision 的 Nixpkgs 负责；客户端不能将配方文件直接作为安装脚本执行。
VLC 播放器标为 `GPL-2.0-or-later`；libVLC 的 LGPL 不代表播放器许可。

后端必须使用 `recipe-revision.txt` 中的完整 SHA：
`f13cc2263db2091fb4650f8029eb334455cbde33`，按内置 appId → attribute
映射选择 `vlc`、`wechat`、`qq`、`gimp`、`inkscape`、`alacritty`。
更换 pin 或扩展来源需要同步审核后端、校验器、schema、来源记录并重新签名。

## 候选镜像和来源范围

六份原始配方均已与 GitHub Contents API 的 Git blob SHA-1、size 及本地
SHA-256 对齐。协调者于 2026-12-11 从本次 mm4 连接实测六份
`https://cdn.jsdmirror.com/gh/NixOS/nixpkgs@REV/path` 与原文的 SHA-256
和字节数一致，本轮也重新核对固定 pin 内的配方字节。
五项配方条目的 `cn` 使用这个候选镜像，`global` 使用固定 revision 的
`raw.githubusercontent.com`。微信的配方镜像审计记录仍保留，但其发布条目
已使用真实 deb。`source-provenance.json` 记录配方与二进制不同的测量对象。
这些是候选地址和已测字节，不是中国大陆任一 ISP 的连通性、速度或稳定性保证。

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
