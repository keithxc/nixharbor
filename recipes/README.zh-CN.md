# Store 内置配方

仅接受 vlc、wechat、qq、gimp、inkscape、alacritty。Nixpkgs 固定为编译时
`NH_NIXPKGS_REV`，由共用的 `nixpkgs.nix` 同时锁定 revision 和上游 narHash，
通过带固定内容摘要的 `builtins.fetchTarball` 复用名为 `source` 的完整树。
当前树为 `/nix/store/5nkhmqz763hkvibmrjbwfapcvva1zmcx-source`。
配方不读取 channel 或用户 profile。目录内容均不作为命令、
Nix 表达式或可执行文件名执行；所有构建参数通过独立 argv 传递。

`nixpkgs-attr.nix` 将下载的已签名配方摘要与固定 revision 中该应用的受审查
配方文件再次比较，只构建内置映射属性。目录的 size/hash 表示配方文件的原始
字节，不表示整个依赖闭包。

另有 `verified-deb-wrap` 和 `verified-appimage-wrap`，仅允许微信与 QQ。
下载的实际字节经 C++ SHA-256/size 检查，Nix 以 `recursive = false` 导入本地
文件并再次校验原始字节摘要。deb 复用固定版本 nixpkgs 的 wechat / qq，
仅 overrideAttrs 替换 src，保留双架构的上游依赖、launcher、桌面项和图标。
AppImage 由固定版本
Nixpkgs 的 appimageTools 包装。未实机验证厂商新版本的依赖完整性、输入法、
登录、消息或文件传输；不能据此宣称应用上架验收完成。

每个构建使用用户状态目录 roots 下的唯一 out-link，成功后才提交 installed.json。
桌面项与清单通过 fsync、原子 rename、事务日志及 flock 协同提交和恢复；失败
更新在提交前失败时保留上一版本；manifest rename 后异常也保留已提交 root。
成功更新持久化后释放上一版本的 gcroot，恢复日志也会完成该清理。
卸载仅移除该应用自己的 gcroot
符号链接，不调用 Nix GC、不修改系统/profile。打开应用直接执行已安装的固定
bin 路径，并与构建分开管理进程寿命。

默认卸载保留个人数据。显式清理仅针对 XDG_CONFIG_HOME、XDG_CACHE_HOME 中的
vlc / WeChat / QQ / GIMP / inkscape / alacritty 对应目录，拒绝符号链接；
不删除聊天文档、下载目录或未知厂商数据位置。桌面项写入 XDG_DATA_HOME/applications。
正常的 HOME/XDG/state 目录符号链接在建立管理边界时解析，个人数据的应用目录
本身为符号链接时仍拒绝显式清理。

单元测试以真实状态文件执行事务，下载与 Nix/启动执行器由内部 Hooks 替换。
测试强制要求 MYGIT_TESTS_DIR，包含独立进程锁竞争，完全不调用宿主 Nix。
