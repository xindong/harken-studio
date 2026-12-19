# 仓库质量约束

| 任务 | 核对内容 |
|---|---|
| 提交 PR | [PR 模板](../../.github/PULL_REQUEST_TEMPLATE.md)、[填写与 DCO 签署要求](COMPLIANCE_AUDIT_RULES.md#pr-治理)、[审核通知](automation-flow.md#审核通知) |
| 调整产品依赖 | [产品边界与格式归属](../standard/README.md)、[本地检查](automation-flow.md#本地检查) |
| 引入或升级第三方依赖 | [许可证准入与登记](DEPENDENCY_POLICY.md)、[授权与供应链检查](COMPLIANCE_AUDIT_RULES.md#授权与供应链) |
| 变更网络请求或本机存储 | [数据流与本机留存](DATA_FLOW_INVENTORY.md)、[隐私与凭据检查](COMPLIANCE_AUDIT_RULES.md#隐私与凭据) |
| 排查巡检结果 | [风险等级](COMPLIANCE_AUDIT_RULES.md#风险等级)、[报告字段与样例](finding-schema.md)、[Issue 复查](automation-flow.md#问题台账) |
| 发布前核对 | [人工门禁](COMPLIANCE_AUDIT_RULES.md#发布前人工门禁)、[第三方发布义务](DEPENDENCY_POLICY.md#发布义务) |

## 维护入口

- [合规巡检规则](COMPLIANCE_AUDIT_RULES.md)与[检查脚本](../../.scripts/REPO/compliance/)同步维护。
- [巡检与报告流程](automation-flow.md)对应[合规巡检](../../.github/workflows/compliance-audit.yml)和[审核请求通知](../../.github/workflows/pr-review-notify.yml)两个仓库工作流。
