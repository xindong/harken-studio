# 合规报告字段

## 报告结构

| 字段 | 含义 |
|---|---|
| `schema_version`、`project` | 当前为 `1` 和 `harken` |
| `generated_at` | UTC 生成时间，ISO 8601 格式 |
| `scope` | `full_tracked_tree`，有 PR 上下文时为 `full_tracked_tree_and_pull_request` |
| `summary`、`highest_severity` | 各等级数量与最高等级。无发现时各项为 0，最高等级为 `none` |
| `findings` | 发现项数组，按风险从高到低排列，同级依次按分类、规则 ID 和文件排序 |

## 单条发现项

| 字段 | 含义 |
|---|---|
| `rule_id`、`category` | 规则编号与分类 |
| `severity` | `critical`、`high`、`medium`、`low`、`info` |
| `title`、`detail`、`recommendation` | 问题标题、影响说明与处理建议 |
| `file`、`line`、`evidence` | 仓库相对路径、行号与脱敏证据。无法提供的字段为 `null` |
| `fingerprint` | 关联 Issue 的主键。用竖线依次拼接规则 ID、文件、证据。缺文件时中段留空。末段优先用证据，其次用行号，都缺失时留空 |

例如，某条依赖归档声明缺少哈希校验时，若规则、文件和证据不变，移动声明行不会改变问题指纹。缺少证据时，行号变化会产生新指纹。

## 产品边界报告

产品边界检查单独输出违规数组。每条记录包含检查项 `check`、来源文件 `source`、行号 `line`、所属分区 `owner`、目标分区 `target` 和违规细节 `detail`。无违规时为 `[]`，此数组不参与合规问题台账同步。
