# IMao 正式发布

一次发布对应一个程序版本、一次确定的源码提交和一套固定的安装文件。GitHub Actions 负责构建与上传，发布人在本机核对并签名。第一次审批允许预留发布序号，第二次审批允许公开文件。

## 发布前

1. 在 `develop` 确认发布范围，完成[构建](guides/Build_zh-Hans.md)和[回归测试](guides/Testing.md)。只发布其中一部分时，从 `main` 建立临时 `release/*` 并纳入这次变更，重新验证。正式发布时，在 `main` 上优先使用 `git merge --no-ff` 合入已验证的 `develop` 或临时发布分支。
2. 在 [Version.props](../Version.props) 设置 `IMaoVersion`。版本格式为 `年.月.日.序号`，每天第一版从 `1` 开始。比如 11 月 3 日首版用 `2026.11.3.1`。忽略本地测试包编号，已发布版本不可覆盖。涉及基础资源或启动器协议时，分别检查[资源兼容](ResourceUpdates.md)和[启动器版本](ProgramUpdates.md)。
3. 对照上个正式标签核对玩家能感知的变化，**整篇替换**[本次公告](CloudReleaseNotes.md)。公告用第三人称，写明变化和必要操作，省略内部机制、排障经过和开发用语。公告标题的版本号应与程序一致。
4. 提交版本、公告及发布变更并将 `main` 推送到远端。记录实际发布提交的 40 位 SHA。分支名不能唯一标识本次构建，审批期间分支也可能继续前进。

## 构建与第一次审批

[构建工作流](../.github/workflows/cloud-release-build.yml)区分构建预演和正式发布。`publish=false` 只做验证。正式发布选用已推送的 `main` 提交，`publish=true` 且 `confirm_version` 与 `IMaoVersion` 一致。预演使用临时签名，不能替代正式签名。

首轮审批前核对版本和完整提交号、构建产物的 ID 与摘要、首装 ZIP 与程序分片重组后的文件内容。根入口应与启动器一致。程序版本末段与清单序号分别计数，预演中的序号仅为估计。

第一次批准 `production` 后，`prepare` 在发布锁内分配正式序号并生成请求。每个序号只用于一次[发布事务](../updates/release-state.json)。已预留的序号即使放弃也不能重用。

## 签名与第二次审批

[本机签名脚本](../scripts/Complete-CiRelease.ps1)把签名请求与原始构建、预演、版本和源码提交对应起来。只有核对一致的产物才能签名。签名响应交给[发布工作流](../.github/workflows/cloud-release-publish.yml)，第二次批准 `production` 前再核对同一组来源和请求。云端验证签名、附件与草稿，公开后验证下载，再一并更新以下三个记录。

| 记录 | 发布成功的判据 |
|---|---|
| [stable.json](../updates/stable.json) | 稳定渠道返回本次版本、序号和已核准的附件 |
| [channel-state.json](../updates/channel-state.json) | 渠道状态与稳定清单对应 |
| [release-state.json](../updates/release-state.json) | 事务完成，已分配的最大序号没有后退 |

再检查 [GitHub Releases](https://github.com/kahvia-d/IMAO/releases) 的首装包和公告，确认镜像同步结果。GitHub 与 Mirror 酱复用同一份首装 ZIP，观察实际旧版检查更新和全新安装结果。

## 中断后从哪里继续

构建失败时不能把预演结果当作正式版。已开始的事务须使用同一批封存产物、请求和序号继续。先核对事务阶段，再判断是否能重试失败作业。来源不一致、附件多余或内容不同都要停止。不得以另一份构建替换同一版本，也不得在附件未经验证时推进稳定清单。镜像重试前核对当前稳定版本，已发布的附件保持不变。

客户端验证见[程序更新](ProgramUpdates.md)与[地图资源更新](ResourceUpdates.md)。
