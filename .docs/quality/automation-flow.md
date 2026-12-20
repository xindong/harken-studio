# 仓库巡检与报告

## 本地检查

在仓库根目录用 Python 运行 `.scripts/REPO/compliance/` 下的两项独立检查。按下表设置参数，报告写入 `.temp/compliance/`。

| 检查 | 脚本 | 参数 | 失败条件 |
|---|---|---|---|
| 合规巡检 | `compliance_audit.py` | `--fail-on high` | 任一分类出现高风险或严重问题，或扫描执行失败 |
| 产品边界 | `product_boundary_check.py` | `--strict`、`--json-out .temp/compliance/product-boundary.json` | 发现任何边界违规，包括构建依赖、头文件、生成器归属或跨产品测试引用违规 |

合规巡检默认输出 JSON 和 Markdown 两种格式的 `compliance-report`。产品边界检查单独输出 `product-boundary.json`。

本地默认不检查 PR 描述和签署记录。复现 PR 检查需要对应的 `GITHUB_EVENT_PATH` 事件文件和包含目标提交、来源提交的 Git 历史。

## GitHub 触发与产物

`Compliance Audit` 由 `.github/workflows/compliance-audit.yml` 定义，不按变更路径筛选。巡检生成 JSON 后，即使门禁失败也会尝试发布报告。Actions Summary 列出风险统计和全部发现项，`compliance-audit` artifact 保存已生成的检查结果与发布记录。发布失败时仍尝试上传已有文件。

| 触发 | 额外检查 | GitHub 写入 |
|---|---|---|
| PR 新建、推送更新、重开、编辑描述 | 按目标分支模板检查描述，核验本次引入的提交 | 同仓 PR 更新同一条报告评论，超长时截断。fork PR 不写评论 |
| 推送到 `main` 或每日北京时间 09:00 | 无 | 仅 Summary 与 artifact |
| Actions 手动运行 | 无 | 同步问题台账，在固定的 `Compliance Audit` 汇总 Issue 追加摘要，不点名通知 |

工作流需要仓库内容读取权限以及 Issue 和 PR 写入权限。写入评论或台账需要 `GITHUB_REPOSITORY` 和具备对应权限的 `GITHUB_TOKEN`。缺少配置或写入失败会使发布步骤失败。

## 问题台账

仅手动巡检按 `fingerprint` 匹配合规问题。问题使用 `qa`、`qa/report/compliance` 和 `severity/<等级>` 标签，汇总 Issue 用 `qa/report-feed` 标识。

| 原有记录 | 本次结果 | 自动状态 |
|---|---|---|
| 无 | 首次发现 | `qa/status/new` |
| 已有 | 仍存在 | `qa/status/persistent` |
| 未关闭 | 未复现 | `qa/status/not-reproduced` |
| 已标记待复查 | 仍存在 | `qa/status/recheck-failed` |
| 未关闭且已标记待复查 | 未复现 | `qa/status/recheck-passed` |

修复后由负责人添加 `qa/manual/ready-for-recheck`，复查结果优先于普通状态。确认解决后人工关闭，再次复现时自动重开。同步会重写复现问题的标题和正文，保留负责人、人工标签与评论。人工备注写在评论中。

## 审核通知

`Review Request Notify` 由 `.github/workflows/pr-review-notify.yml` 定义，独立处理个人审核请求。收到 `pull_request_target` 的 `review_requested` 事件时，按已登记的审核人邮箱查找飞书用户，根据目标分支的 CODEOWNERS 汇总审核区域并立即发送 PR 卡片。流程仅读取仓库内容与 PR 信息，不检出或执行 PR 分支代码。

仓库需配置 `FEISHU_APP_ID` 和 `FEISHU_APP_SECRET`，应用需有获取令牌、按邮箱查人和发送私聊消息的权限。手动测试也会向所选审核人发送飞书私信。合规巡检不依赖飞书。
