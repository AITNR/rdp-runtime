# Yomori / AUTO-MAS 共享 RDP 运行时试验包

## 本地独立会话 SDK

除原来的原生组件打包，现新增可独立使用的 **Windows x64 C ABI（实验 v1）**。应用只调用自己的 `rdp_runtime`，无需 Yomori GUI 或 AUTO-MAS 源码；Windows 适配层仍使用锁定来源的 `ycn_rdp.dll` 和同批次依赖。独立 CMake 消费者通过 `find_package(rdp_runtime 0.1 CONFIG REQUIRED)` 接入。

- [SDK 接口与生命周期](docs/session-api.md)
- [编译、接入和实测矩阵](docs/acceptance.md)
- [独立 C 消费者](examples/consumer/main.c)
- 打包格式已升级为 `0.1.0-rc.2`，桥 ABI 仍为 1；老 `rc.1` 包仍由旧版打包工具消费。
- 不动 Windows 许可、系统并发策略或远程 Windows 用户。没有通过真实双用户验收前，不称为稳定版。

以下保留初始共享原生打包基线（rc.1）与其历史证据。

版本：0.1.0-rc.1（Windows x64，试验版）。这是一份由用户批准的隔离技术试验，未修改正式仓库、未安装或运行远程桌面服务、未上线。

## 本次拆哪一层

一个生产流程输出一个 **app-local** SDK ZIP，里面一起包含 FreeRDP/WinPR、FFmpeg 相关 DLL、OpenSSL/cJSON/zlib、Yomori 的原生 C ABI 桥接 ycn_rdp.dll、头文件、桥接和 cJSON 进口库、同一次构建 PDB、能力表、构建锁、逐文件 SHA256、原生核验报告及许可/实际源代码出处。Yomori 复用全套 native-out 文件；AUTO-MAS 仍编译自己的 auto-mas-local-rdp.exe，只把这套头文件和库当依赖。双方安装包各自带一份，不写系统 DLL；一个应用更新也不影响另一个。

候选没有把源代码强行搬进新命名空间：第一阶段单一生产源仍是**固定的 Yomori 提交**。待两边真机过关再决定是否把原生源码/补丁的维护权迁到独立小仓。保留旧构建路径也便于隔离比对历史行为；MAS 的本地预览宿主、Yomori 的 WinUI/通道、卡关逻辑，以及双方选择使用的服务端组件都不在共享包里。

| 约束 | 固定值 |
|---|---|
| Yomori 原生生产源 | f25b29810bbb0a1f63aba0550e485e8d408ffe1e |
| AUTO-MAS 客户端校验 | 7f295226ea8e102cd4bcc924c432116aa7b9c0a0（AITNR/AUTO-MAS dev） |
| FreeRDP/WinPR | FreeRDP 3.32.0 / d27a4f7c1c63b62a5e60e5d939ad116cfb58ffc1 |
| FFmpeg | 9.0.2；avcodec、avutil、swscale、swresample；原有硬解编译条件不变 |
| 构建工具依赖 | vcpkg 10541e317a660f4165ba4ac2851ab54a8d4577b1，x64-windows 和 Release |

## 如何试

1. 在已授权的**私有试验仓库**放入这份目录。在 GitHub Actions 手工发起 [.github/workflows/runtime-candidate.yml](.github/workflows/runtime-candidate.yml)。模板固定检出两边源码，调用 Yomori 的原生生产入口，检查解码/依赖、打包后走两份 opt-in 补丁，再比较两边指定 DLL 的 SHA256；通过后才上传短期试验 Artifact。不创建 Release，不改任何原仓分支。不要本地绕过项目规定去编译 Yomori。
2. 需要单独接入时，将 patches/ 中对应补丁应用到表中基线。两个包装脚本新增参数 RdpRuntimeBundle、RdpRuntimeSha256、RdpRuntimeTool，要么全给，要么都不给。Yomori 另给工作区内的新 OutDir；AUTO-MAS 给空的 OutputDirectory。没有参数时保持旧行为。ZIP 与 SHA 应来自确定的 CI run；后续生产使用应把可信 SHA 锁进消费者的版本清单，并独立进行产物签名或证明。**ZIP 附带的未签名 SHA 只证明匹配，不证明发布者身份。**
3. 在隔离 Windows x64 机器把两边试验产物当作便携/测试安装，分别检查 DLL 加载、软件解码、连接/首帧、重连、断开、尺寸变化和键鼠；设备支持时另测 AVC444 硬解/直显、非直显回退、Yomori 的预览取样与卡关判断不回归。复核 MAS 旧 vendored 快照与候选体感差异，至少覆盖暂停恢复、关键帧、退出清理。只连接自己授权的测试会话；生产会话不作为试验台。
4. 任一边失败：停止使用新包，删掉**这次**试验输出目录或另选一个空目录，不给三项实验参数，恢复各自的旧构建入口。不会覆写旧版本，不做动态替换或自动升级。

## 实际验证和界限

- 从 [Yomori 原 Actions](https://github.com/AITNR/Yomori/actions/runs/50216892806) 下载了同一成功运行的 [native-dlls](https://github.com/AITNR/Yomori/actions/runs/50216892806/artifacts/17191372945)，只读用于本次离线审计，不随本附件分发。原 Windows 产物记录的六个补丁 SHA 与当前源码的 CRLF 检出形式一致；Linux 审计在临时目录复现该换行格式，未跳过上游核验。
- 实际审计了 **13** 个 AMD64 DLL，原 PE 依赖闭环/FFmpeg 组件/硬解导入证据检查通过。ycn_rdp.h 的 **40** 个导出都在 DLL 中；MAS 的 **12** 个调用签名和两份共享结构体字段声明匹配。静态证据不等于二进制运行行为等价，原版两边已有补丁差异。
- 两个补丁在上述干净基线确实应用、回退和再次应用通过，并做了 diff --check。离线包装守卫实测 **7/7**：双输出布局中真实原生 DLL 字节一致；错总哈希、篡改单文件、越目录 ZIP 路径、非空输出、缺失 SDK 导出、错误 PE 架构均拒绝。用于守卫测试的两个 COFF 库是测试桩，非链接产物，也不在附件中。
- **这次没有执行新的 GitHub Actions**，所以无本次生成的正式 SDK ZIP，也没有验证 AUTO-MAS 新宿主实际链接、两边完整安装包或 Windows 真机画面/连接。未触碰任何正在运行的会话。所有生产验证仍待执行模板和第 3 步。

## 许可、来源与发布

候选桥接基于 Yomori GPL-3.0；AUTO-MAS 自己的宿主仍为 AGPL-3.0。FreeRDP 和 WinPR 是 Apache-2.0；两仓此配置列 FFmpeg 为 LGPL-2.1-or-later，其他运行库随真实产物提供实际声明。公共包不会因为另建仓库就变成 Apache 或去掉原有版权。此阶段**不对外分发二进制**；若要发行，再复核实际 FFmpeg configure、补丁/源码和构建对应性、分发义务和许可声明。保留旧快照的源码与许可，另记清试验运行时基线。当前附件材料没有收录第三方 DLL、凭据、日志或开发目录。

## 复现离线部分

从对应 Action 下载原 native-dlls 并解压到单独目录，两个 Git checkout 保持干净：

    python -B runtime.py audit --yomori YOMORI --mas AUTO_MAS --native NATIVE --windows-checkout-eol
    python -B test_offline.py --native NATIVE

--windows-checkout-eol 仅用于审计旧 Windows 产物时在 Linux 临时复现补丁的换行。Windows 新生产流程直接核对其自己的源文件。数据文件 baseline-audit.json、patch-validation.txt、test-offline.txt 为本轮实际记录。

预编译资产的发布边界、消费者校验和当前阻塞见 [Release 准备清单](docs/release-readiness.md)。

## Windows 候选交付

维护者可手动启动 Windows 工作流，用一次性 RSA-3072 公钥接收密封候选。生产、实际导入库链接、两个消费者及 WinUI 编译通过后才上传密文，不上传明文二进制、创建标签或自动发 Release。解封使用接收者本机 DPAPI 私钥及 `tools/Open-Candidate.ps1`，先核对包和源码材料。
