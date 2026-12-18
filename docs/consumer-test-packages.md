# FreeRDP rc.2 双宿主测试构建

一次性测试分支，不修改 AITNR/Yomori main 或 AITNR/AUTO-MAS dev，不发布 Release，不使用生产签名密钥。使用原生 Actions Windows runner。

- 固定公开的 `Yomori-core/rdp-runtime v0.1.0-rc.2` Windows x64 Release ZIP，SHA-256 `23283331df470fe7b1726982d000fc3cb6b554691642632e304e695535f5de1b`。失败即停，不回退到宿主内置源码。不改 Windows RDP 服务，独立 C/C++ SDK 不在这一版的发布 ZIP。
- Yomori `f25b29810bbb0a1f63aba0550e485e8d408ffe1e`：复用该提交的 `.github/workflows/build.yml` 对应构建和打包步骤。仅在 CI 工作区内应用组织仓库的 opt-in 补丁，输出自包含 WinUI 绿色 ZIP 和 Inno Setup EXE。许可证使用仓库锁定的冻结副本。
- AUTO-MAS `7f295226ea8e102cd4bcc924c432116aa7b9c0a0`：复用该提交的 `.github/workflows/ci-package.yml` 和对应本地 Actions 步骤。共享 SDK 的导入库只用于重编译项目自己的原生预览宿主；安装器按原 Rust/WebView2 路径构建。两个包均带匹配版本的 AUTO-MAS 应用引导 Runtime（并非 FreeRDP）和固定提交的后端。开发版应用首用仍可能需要联网安装后端依赖及查看初始化提示。
- 两个安装器均在隔离 runner 用自己的实际安装入口验证；包内所有 13 个共享 DLL 都作逐文件 SHA-256 比对，便携包按实际 ZIP 重读，安装包按静默装出文件核验。不连接真实 RDP、不登录账户、不启用游戏或脚本。
- GitHub Actions 只上传加密的候选包。GitHub Release、镜像发布、默认分支均不变。安装测试建议先用 Windows 沙盒或独立虚拟机，避免覆盖正式版；也可先解压便携版。
