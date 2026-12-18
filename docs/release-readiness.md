# Release 准备清单：0.1.0-rc.2（尚未发布）

这条分支只交付候选源码。公开仓库的手动 CI 会做验证，**不上传明文候选**，也不会自动打标签或创建 Release。源码、候选 Actions 产物、可长期消费的 Release 并不是同一件事。目前没有公开下载版本。

## 两种资产，不相互替代

| 资产 | 消费者 | 下游无需重复做 | 仍然需要 |
|---|---|---|---|
| `rdp-runtime-0.1.0-rc.2-win-x64.zip`，保留 `ycn_rdp.dll` ABI 1 | Yomori、现有 ABI 兼容项目 | 构建 FreeRDP、FFmpeg、桥接及其原生依赖 | 构建自己的程序，随程序目录分发这套依赖；先核对源码/依赖锁、调用合约、x64 与 VC Runtime |
| 独立会话 SDK（实验） | 采用 `rdp_runtime.h` 的 C/C++ 新项目 | 预编译静态库和本库的会话逻辑 | 链接自己的程序、带上对应的 app-local Windows 后端；它只提供软件帧，不替代 Yomori 的 GPU/AVC444 路径 |

## 固定版本的下游消费步骤（未来资产发布后）

1. 在下游版本库固定 Release tag、生产源码提交、Windows x64、可核对的**外部可信 SHA-256**，及 `runtime.py`、`abi-lock.json` 的同批固定提交。不要跟踪 `latest` 或只信任不经独立审查的归档内 checksum。
2. 用 GitHub Release 的**资产下载**获得指定 ZIP，不拿页面自动生成的源码 ZIP 代替。解压前核对 SHA-256。
3. 现有桥接消费者用 `stage/verify-stage` 校验包清单、全部 DLL 的架构和摘要、桥的 ABI 与原生依赖锁。生产打包后从输出目录再次验证全部 13 个 DLL。不要写系统 DLL 目录；保留 PDB 作为同批调试产物。

~~~
gh release download <fixed-tag> --repo AITNR/rdp-runtime --pattern rdp-runtime-0.1.0-rc.2-win-x64.zip --dir downloads
python -B runtime.py stage --bundle downloads/rdp-runtime-0.1.0-rc.2-win-x64.zip --sha256 <trusted-release-sha256> --layout yomori --out native-out
python -B runtime.py verify-stage --bundle downloads/rdp-runtime-0.1.0-rc.2-win-x64.zip --sha256 <trusted-release-sha256> --layout app --out packaged-app
~~~

## 发布前的门槛

- 以真实、同批的原生和导入库构建 rc.2，并保留验证报告、来源提交及本次构建的依赖、补丁和工具链。核对 GPL/第三方许可证、对应源码/构建脚本的交付方式，以及本库源码自身的许可证决定；打包脚本已有上游许可副本，但这不能代替维护者完成分发审查。
- 相同字节跑完 Yomori 与 AUTO-MAS 的完整消费；校验 13 DLL、干净加载、原生 ABI / H.264 / GFX、符号配对；记录实际验证过的硬件/会话，不以构建选项代替实测。
- 维护者审批后再准备固定 tag、可验证资产和签名或证明文件；审核用产物不要当成可长期取用的公开依赖。
