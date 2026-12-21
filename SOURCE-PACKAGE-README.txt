芥子还原 · 懒人版

安全提醒：Defender 在自检解包时隔离了临时组件。结论待复核，请勿恢复、放行、运行或发布程序。

首页增加“一键装机”，适合在 Windows PE 中清空一整块内置硬盘并安装 Windows。
本版只从源码本地构建。程序界面、文件名、属性显示名称和 version 命令不显示版本号。不检查在线更新。

这个目录可单独作为仓库根目录。请保留 .gitignore、.gitattributes 和所有第三方许可。
构建使用当前目录中的代码、脚本和随附依赖，不需要另一版源码。
本源码包不含 EXE 或自动上传工作流。运行库、启动与救援资源按上游授权保留。

只维护源码时无需编译或运行 EXE。请在 SeedRe-Easy 目录单独管理本版的 Git 记录。
如需重新生成源码包，可使用 py -3 tools/package-source.py --out-dir temp/source-export。

以下是安全复核通过后使用的本地构建说明。详见 README.md、WIZARD.md。
  .\build-wizard.ps1 -ToolchainParent C:\Toolchains -Target portable

在脚本显示的本地目录中选择一个 EXE。纯 64 位 PE 使用 -x64.exe。
程序能写入磁盘。请提前备份。启动盘和安装 ISO 需另行准备。
