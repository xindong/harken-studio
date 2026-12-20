# 仓库巡检与报告

## 本地检查

在仓库根目录用 Python 运行以下脚本。

| 检查 | 脚本 | 参数与失败条件 |
|---|---|---|
| 合规巡检 | `.scripts/REPO/compliance/compliance_audit.py` | 无需参数。遇到高风险或严重问题时返回失败 |
| 产品边界 | `.scripts/REPO/criterion/product_boundary_check.py` | `--strict` 遇到任何边界违规时返回失败。仅供单独运行，未接入 GitHub 检查 |

本地巡检默认只生成 `.temp/compliance/compliance-report.md`。复现 PR 描述与 DCO 检查需要用 `GITHUB_EVENT_PATH` 指定 PR 事件文件，并保留目标提交和来源提交的 Git 历史。

## GitHub 触发与报告

`.github/workflows/compliance-audit.yml` 定义的 `Compliance Audit` 每次独立检查当前提交的完整已跟踪文件树。发现高风险或严重问题时，巡检在发布报告和处理本轮发现项后返回失败。

| 触发 | 额外检查与发布 |
|---|---|
| PR 新建、推送更新、重开或编辑 | `Full-tree compliance audit` 按目标分支模板检查描述，核验本次引入提交的 DCO 签署。同仓 PR 更新同一条报告评论，fork PR 不写评论。均不创建 Issue |
| 每日北京时间 09:00 或 Actions 手动运行 | `Repository compliance audit` 根据本轮全仓巡检结果自动创建 Issue |

Actions Summary 和 PR 评论共用一份 Markdown 报告。未发现问题时只显示通过结论、检查范围和本次运行链接。有发现时按风险等级、规则编号和文件排序，列出问题详情、判定依据、证据和整改建议。若正文超出展示上限，可下载 `compliance-audit` 附件查看完整的 `compliance-report.md`。

## 定时和手动巡检自动创建 Issue

定时和手动巡检共用一个有 Issue 写入权限的任务，串行执行。任务直接使用本轮发现项，按规则编号、文件和证据去重，缺少证据时使用行号。提单覆盖所有风险等级。

Issue 标题采用 `[规则编号] 问题标题`，标签为 `compliance` 和 `severity/<等级>`。正文复用报告中该项的完整描述，并附提交和运行链接。若同一问题已有未关闭的自动提单，任务会跳过该项。已有 Issue 由维护者处理，巡检不会改写、关闭或重开。

## 审核通知

`Review Request Notify` 由 `.github/workflows/pr-review-notify.yml` 定义，独立处理个人审核请求。收到 `pull_request_target` 的 `review_requested` 事件时，按已登记的审核人邮箱查找飞书用户，根据目标分支的 CODEOWNERS 汇总审核区域并立即发送 PR 卡片。流程仅读取仓库内容与 PR 信息，不检出或执行 PR 分支代码。

仓库需配置 `FEISHU_APP_ID` 和 `FEISHU_APP_SECRET`，应用需有获取令牌、按邮箱查人和发送私聊消息的权限。手动测试也会向所选审核人发送飞书私信。合规巡检不依赖飞书。
