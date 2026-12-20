# 仓库巡检与报告

## 本地检查

在仓库根目录用 Python 运行以下脚本。

| 检查 | 脚本 | 参数与失败条件 |
|---|---|---|
| 合规巡检 | `.scripts/REPO/compliance/compliance_audit.py` | `--fail-on high` 遇到高风险或严重问题时返回失败 |
| 产品边界 | `.scripts/REPO/criterion/product_boundary_check.py` | `--strict` 遇到任何边界违规时返回失败。仅供单独运行，未接入 GitHub 检查 |

合规巡检默认在 `.temp/compliance/` 生成 `compliance-report.json` 和 `compliance-report.md`。本地复现 PR 描述与 DCO 检查需要用 `GITHUB_EVENT_PATH` 指定 PR 事件文件，并保留目标提交和来源提交的 Git 历史。

## GitHub 触发与报告

`.github/workflows/compliance-audit.yml` 定义的 `Compliance Audit` 每次独立检查当前提交的完整已跟踪文件树。高风险或严重问题会使 `Full-tree compliance audit` 失败，已生成的报告仍会发布。

| 触发 | 额外检查与发布 |
|---|---|
| PR 新建、推送更新、重开或编辑 | 按目标分支模板检查描述，核验本次引入提交的 DCO 签署。同仓 PR 更新同一条报告评论，fork PR 不写评论 |
| 每日北京时间 09:00 | 仅生成全仓巡检报告 |
| Actions 手动运行 | 根据全仓巡检结果自动创建 Issue |

`publish_report_to_github.py` 读取本轮 JSON，在 Actions Summary 列出风险统计和全部发现项。PR 评论使用 Markdown 明细，超长时截断。完整的 JSON 和 Markdown 随本轮 `compliance-audit` artifact 提供。

## 手动巡检时自动创建 Issue

只有手动触发的 `Create compliance issues` 任务有 Issue 写入权限。它读取本轮报告，按规则编号、文件和证据去重，缺少证据时使用行号。

新建的 Issue 带有 `qa`、`qa/report/compliance` 和 `severity/<等级>` 标签。若已存在同一问题的未关闭自动提单，任务会跳过该项。已有 Issue 由维护者处理，巡检不会改写、关闭或重开。

## 审核通知

`Review Request Notify` 由 `.github/workflows/pr-review-notify.yml` 定义，独立处理个人审核请求。收到 `pull_request_target` 的 `review_requested` 事件时，按已登记的审核人邮箱查找飞书用户，根据目标分支的 CODEOWNERS 汇总审核区域并立即发送 PR 卡片。流程仅读取仓库内容与 PR 信息，不检出或执行 PR 分支代码。

仓库需配置 `FEISHU_APP_ID` 和 `FEISHU_APP_SECRET`，应用需有获取令牌、按邮箱查人和发送私聊消息的权限。手动测试也会向所选审核人发送飞书私信。合规巡检不依赖飞书。
