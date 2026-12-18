# rdp-runtime / Windows x64 本地验收

此次产物是**实验 SDK，不是正式版**。它不需要 Yomori GUI 进程；不包含 RDP 服务端、Windows 用户管理或桌面授权。

| 任务 | 证据 | 结论 |
|---|---|---|
| T0 复现 | 以 `707c1e0` 起步；用 [Yomori Actions #50216892806](https://github.com/AITNR/Yomori/actions/runs/50216892806) 的 `native-dlls` (artifact 17191372945)。工作流 head 为 `f25b298`，原压缩包 SHA-256 为 `8d50b9e9d48a4aa9082ca9df6b429d17cc8e2a629f6778b925ee57a83a6e2491`。两份补丁在指定提交上应用、撤回、逐字节回到原样、再次校验。 | 本地基线通过；没有运行本仓的发布候选工作流。 |
| T1 构建与消费 | 13 个 AMD64 DLL，40 个 bridge 导出与锁一致，12 个 MAS 调用和 2 个结构体声明通过。MSVC C 程序编译并核对实际 DLL 路径、ABI 和 sizeof/offsetof；本地用动态加载，真厂商导入库路径加入 CI、尚未执行。离线打包测试 13/13，故意篡改原未比较的 `swresample-7.dll` 并删除 `z.dll` 后正确失败。 | 本地通过；取得真实 import library 后需运行本仓 CI。 |
| T2 原生与双用户 | 原版 DLL 干净加载，真实软件 H.264 fixture 解码通过。新库用两条独立本机回环 TCP 连接测试早期失败、拒绝输入及释放；同一进程 20 轮、40 次回环失败，约定采样点的进程句柄均为 230。 | 本机原生错误路径通过；不是 Windows 登录、桌面首帧或输入归属证明，硬解未验收。 |
| T3 SDK | 公开 C ABI，结构体带 size/abi，按连接串行、跨连接独立、代次校验、显式重连、幂等关闭、后端可注入。合成测试覆盖两路隔离、旧帧/输入拒绝、取消、超时及 100 轮创建和关闭。CMake 安装后，在仓外仅用 `find_package` 构建、链接并运行独立 C 消费者，从真 DLL 启动桥接；凭据回调故意拒绝，不建立连接。 | Windows x64 SDK 本地试用候选；尚无成功登录、重连和桌面输入验收。 |
| T4/T5 两端与分发 | 已保留旧入口并增加 CI 验证。没有在本机改动现装 Yomori、AUTO-MAS，也没有部署至其他主机、推送、发布或进行法律/再分发审查。 | 不通过发布门槛。 |
| T6 主机管理 | 不枚举、不新建、不注销 Windows 用户或会话。 | 不在 RDP 客户端候选范围。 |

## 独立开发者入口

Windows x64 + CMake + MSVC。构建适配层需要受信的桥接头文件；**消费已安装 SDK 时只需本 SDK 头文件和 LIB，不需要 Yomori 或 AUTO-MAS 源码**。Windows 后端运行时仍使用固定来源的原生 DLL，并要求对应 VC Runtime。

~~~powershell
# 在 Visual Studio Developer PowerShell。$HeaderDir 指向同批次 ycn_rdp.h 目录。
# $NativeDir 指向验过来源和 SHA 的完整原生目录。输出均为独立新目录。
cmake -S . -B out/build-x64 -A x64 "-DRDP_YCN_INCLUDE_DIR=$HeaderDir" "-DRDP_TEST_NATIVE_DIR=$NativeDir"
cmake --build out/build-x64 --config Release
ctest --test-dir out/build-x64 -C Release --output-on-failure
cmake --install out/build-x64 --config Release --prefix out/sdk-win-x64
cmake -S examples/consumer -B out/consumer -A x64 "-DCMAKE_PREFIX_PATH=$PWD/out/sdk-win-x64" "-DRDP_NATIVE_DIR=$NativeDir"
cmake --build out/consumer --config Release
ctest --test-dir out/consumer -C Release --output-on-failure
~~~

原生 ABI 检查：`tests/native_abi.ps1` 可选 `-ImportLibrary` 走 COFF 静态导入；不传则动态加载。独立 C 消费者代码在 `examples/consumer/main.c`。没有平台头依赖的测试后端场景在 `tests/session.cpp`。

## 实机还差哪一步

使用独立、受授权的 Windows 多用户测试主机和两个不同的测试身份。调用方自行从已有可信凭据来源实现 resolver，不传给开发聊天或日志。确认主机侧会话身份后，才开始输入验收：

1. A、B 各显示不同的动态计数／标记，先只接收画面并对上其会话。运行 30 分钟，记录两路首帧和重连 p50/p95，不记录未经授权的桌面图。
2. 各做至少 100 次带序号输入；再暂停、断开、重连和调整 A，确认 B 仍持续更新且只收到属于 B 的输入；交换测试。
3. 20 次每路重连、100 次关闭后核对资源与可重用性；分开报告认证、证书和传输错误。另做 AMD/NVIDIA 可用硬解和强制软件回退，不从编译配置推断硬解生效。
4. 两个真实下游均复测原路径、新路径及撤回路径，确认主控控制台不切换，最后才允许讨论候选发布及许可证/来源对应。

回滚不是覆盖系统文件：先停止本 SDK 的本地连接，恢复下游旧入口，再用独立目录重建。旧运行时目录、标签及上游构建保持不变。
