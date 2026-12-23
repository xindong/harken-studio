# 对象身份与查询

每个打开的工程持有独立的对象注册表，统一管理创作期对象身份、索引、引用关系、变更日志、原子批量与对象查询。

## 身份与注册表

| 规则 | 说明 |
|---|---|
| 唯一身份 | 创作期对象与子对象统一以 GUID 为唯一身份，对外输出为不带花括号的小写形式；内存跨对象引用直接保存 GUID |
| 对象种类 | 主对象包含 Sound、Container、Track、Segment、Layer、Bus、Action、Variable、Attenuation、Effect、Conversion；子对象包含 Clip、Marker、Binding 与 Effect 槽位条目，记录所属主对象 GUID |
| 物理文件夹 | 对应磁盘目录，以分类桶内相对路径作为身份，不进入对象注册表 |
| 写入封装 | 对象标识、名称、父子关系与分类桶容器对外只读，结构与内容变更仅经注册表原语执行 |
| 维护索引 | 按 GUID 定位对象与子对象；按类型枚举对象；按全工程唯一可调用名定位 Action 与 Variable；双向对象引用索引；Sound 到媒体 ID 的双向引用索引及引用翻转修订号；每次加载或重建分配单调递增的实例编号以识别工程切换 |
| 输出顺序 | 内部索引迭代顺序不代表工程顺序；凡用户可见、写入打包产物或要求确定性的集合（引用方、Bus 输入与 Send 来源、变量消费者、打包 Bus 表、`list_actions` 等），统一按工程树先序（桶顺序 → 桶内根顺序 → 子节点顺序）输出 |

### 注册表写入原语

| 原语 | 语义 |
|---|---|
| 创建 | 创建未挂接对象；未指定 GUID 时自动生成，指定 GUID 已被占用时拒绝 |
| 挂接 / 根挂接 | 挂接子节点或桶根对象，并递归登记子树、子对象、对象引用与媒体引用 |
| 移动 | 变更父级或位置并更新层级关系与变更日志 |
| 改名 | 校验并更新 Action / Variable 可调用名索引与桶根名索引 |
| 摘除 | 递归注销整棵子树并交出所有权供撤销持有；撤销恢复时以原 GUID 重新挂接 |
| 重排子节点 | 调整同一父节点下的子节点顺序 |
| 内容标记 | 声明对象内容已变化，重提子对象、对象引用与媒体引用并记入日志；另提供工程级、目录级变更及强制越过日志地平线的标记入口 |

## 寻址与命令契约

GUI、命令层、IPC、CLI 与 AI 助手共用同一套对象引用格式。对象名称禁止包含 `/`、`\`、`:`，三种写法互不歧义：

| 格式 | 判定方式 | 示例 | 说明 |
|---|---|---|---|
| GUID | 不含 `/` 与 `:` | `3f2a...-...` | 输入接受带花括号形式，输出统一为小写无花括号 |
| 工程路径 | 包含 `/`（仅支持 `/`） | `Layers/Footsteps/Grass` | 分类桶、物理目录、对象名逐级以 `/` 连接 |
| 类型:名称 | 包含 `:` | `Action:Play_Footstep`、`Variable:Speed` | 仅支持全工程名称唯一的 Action 与 Variable |

| 约定 | 规则 |
|---|---|
| 字段命名 | 参数与响应字段统一使用 `snake_case`；主对象参数为 `id`（多对象为 `ids`），关联对象参数为 `<角色>_id`（如 `parent_id`、`target_id`、`child_id`、`bus_id`、`clip_id`、`binding_id`、`conversion_id`、`definition_id`） |
| 预指定 ID | 创建类命令接受可选 `id`（UUID）用于批量编排；已被占用返回 `ID_IN_USE`。写入绑定、效果、Clip、Marker 台账时，调用方给出的子对象 GUID 只能沿用同一所属对象下同类子对象的原有 GUID，已被其他对象或其他子对象占用时同样返回 `ID_IN_USE` |
| 标准身份响应 | 对象统一返回 `id`、`name`、`type`、`path`，子对象另含 `owner_id` |
| 非对象标识 | 媒体与上下文标识保持语义：`source_id`、`platform_id`、`listener_id`、`audition_id`、`template_id`、`schema_id`、`seek_operation_id`；运行时诊断事件中的引擎对象 ID 显式命名为 `runtime_object_id`、`game_object_id` |
| 修订令牌 | `get_project_info`、分页、增量查询和批量结果中的 `revision` 是不透明字符串，调用方只能原样回传或判等。令牌绑定进程内的本次加载，切换或重开工程后失效。跨进程由 CLI 传输层的 `INSTANCE_CHANGED` 检测。令牌格式非法返回 `INVALID_ARGUMENTS` |
| 列表与查询分页 | 统一参数 `skip`（默认 `0`）、`take`（默认 `100`，范围 `1..1000`）、可选 `revision`。响应含 `items`、`total`、`has_more` 和当前 `revision`。翻页时回传前一页的令牌，加载身份或修订号变化返回 `REVISION_CHANGED` |
| 核心错误码 | `NO_PROJECT_OPEN`、`INVALID_ARGUMENTS`、`INVALID_REFERENCE`、`OBJECT_NOT_FOUND`、`AMBIGUOUS_REFERENCE`、`ID_IN_USE`、`REVISION_CHANGED`、`NOT_BATCHABLE`、`BATCH_FAILED` |

## 引用角色

所有跨对象引用由单一角色声明表驱动，统一覆盖正向/反向索引提取、文档编解码及删除对象的引用清理与撤销恢复：

| 角色名 | 来源 | 目标类型 |
|---|---|---|
| `parent` | 对象父级引用 | Bus / 内容对象 |
| `output_bus` | 混音节点与输出字段组 | Bus |
| `send` | 混音发送与发送字段组 | Bus |
| `sidechain` | 混音侧链与侧链字段组 | Bus |
| `effect` | 效果链与效果字段组 | Effect |
| `attenuation` | 空间属性与衰减字段组 | Attenuation |
| `conversion` | 转换字段组与工程默认转换 | Conversion |
| `action_target` | Action 步骤（Play / Stop / PostAction / Reset） | 内容对象 / Action / Container |
| `action_variable` | Action 步骤（SetVariable） | Variable |
| `quantize_reference` | Action 量化参考目标 | 内容对象 |
| `binding_variable` | 参数绑定与调制绑定 | Variable |
| `selection_member` | Container 选择表与转换表 | 内容对象 / Binding / Action |
| `mixing_member` | Container Match / Blend 轴变量 | Variable |
| `clip_target` | Track 时间线 Clip 目标 | 内容对象 |
| `label` | Variable 标签引用 | Variable |

## 变更日志与同步

| 机制 | 规则 |
|---|---|
| 环形变更日志 | 维护单调递增的修订号与容量为 `65536` 的环形变更记录，按 Created、Removed、Moved、Renamed、Touched、Project、Folders、Projection 记录受影响 GUID；子对象重排时位置变化的子对象记为 Moved；切换试听平台或语言导致 Sound 有效音源变化时记一条 Projection，只推进修订号与搜索索引，不产生保存改动 |
| 增量与全量回退 | 消费方按上次修订号拉取增量变更；当请求修订号早于日志地平线或大于当前修订号时标记不完整，触发全量重建（唯一允许的全量重建路径） |
| 写集与通知 | 可撤销命令必须声明写集，执行、撤销与重做均按写集写入变更日志；对象属性与总线变更通知先记入注册表再广播 |
| 索引同步纪律 | 保存跟踪、字段组派生视图、媒体状态缓存与搜索索引只消费变更日志或媒体引用修订号，禁止通过监听对象增删改信号维护索引或缓存 |
| 信号使用边界 | 核心层对工程对象信号的监听仅限运行时同步、实时预览、远程捕获与界面选区联动 |

## 原子批量

| 项 | 规则 |
|---|---|
| 请求格式 | `batch` 接收 `{commands: [{cmd, args}], label?, revision?}`。省略令牌时不检查并发修改。单条写命令需要校验时也可包装成一步批量 |
| 准入与预检 | 仅允许只读命令与可撤销写命令；不可批量命令或嵌套 `batch` 在预检阶段直接返回 `NOT_BATCHABLE`，参数错误返回 `INVALID_ARGUMENTS`，不产生任何改动 |
| 前置校验 | 携带 `revision` 时，加载身份不符、修订号超前或日志已无法覆盖该区间，均在执行前返回 `REVISION_CHANGED`。此校验不受增量查询的 1000 个对象上限限制 |
| 冲突回滚 | 提交前比较令牌至批次开始前的变化与批次实际写入。两侧主对象 GUID 有交集、同时修改 `project` 或同时修改 `folders` 时整批回滚，返回 `REVISION_CHANGED`、`conflicts` 和回滚后的 `revision`。仅工程或文件夹冲突时列表为空，`projection` 单独变化不构成冲突 |
| 保护范围 | 仅读取而未写入的对象不受保护。目标已被删除时由步骤返回 `OBJECT_NOT_FOUND`，外层返回 `BATCH_FAILED` |
| 重发边界 | 沿用原令牌并再次写到相同对象会触发冲突。若重发时没有实际写入（如改成已有名称），或只创建了不同 GUID 的新对象，则不会因对象交集被拒绝 |
| 成功提交 | 全部步骤成功且无冲突时合并为单次撤销并返回 `results` 与 `revision`；未产生实际撤销子步骤的空批量不写入撤销栈、不清空重做栈 |
| 失败回滚 | 任一步失败即逆序撤销已执行步骤、按写集刷新变更日志并保持原重做栈不变，返回 `BATCH_FAILED` 及失败项 `index`、`command`、`error` 与已执行 `results` |

## 对象查询与检索

对象查询仅依赖对象注册表与 `get_item_info` 共用的对象文档视图，不维护独立的手工字段表：

| 命令 | 参数与行为 |
|---|---|
| `query_objects` | 参数 `{from?, types?, navigate?, where?, order_by?, select?, skip?, take?, revision?}`。依次执行：1）起始集合（省略 `from` 为全工程已注册对象）与 `types` 过滤；2）`navigate` 图导航（`children`、`descendants`、`parent`、`ancestors`、`references_from`、`references_to`，引用轴支持 `roles` 过滤，每步去重）；3）内置字段 `where` 过滤（`id`、`name`、`type`、`path`、`notes`、`owner_id`）；4）对剩余候选按对象文档执行 JSON Pointer（以 `/` 开头，如 `/components/mixnode/volume`）过滤；5）按 `order_by`（默认 `path` 升序）排序分页并按 `select`（默认 `id`、`name`、`type`、`path`，子对象含 `owner_id`）投影。操作符支持 `eq`、`ne`、`lt`、`le`、`gt`、`ge`、`in`、`contains`、`starts_with`、`ends_with`、`exists`（值若提供须为布尔） |
| `search_objects` | 参数 `{text, types?, skip?, take?, revision?}`。内存三元组倒排索引覆盖对象名称、路径、备注与 Sound 当前有效源文件名；查询时按实例编号、音源投影修订号与变更日志惰性增量更新，超过失效阈值自动压缩重建。排序优先级：完全匹配 > 前缀匹配 > 子串匹配 > 三元组相似度，同分按 `path` 与 GUID 排序 |
| `get_references` | 参数 `{id, direction?: "to" \| "from" \| "both", roles?, skip?, take?, revision?}`。直读正向与反向引用（支持对象与子对象），分页返回 `{direction, role, referrer_id, referrer, referrer_object_id?, referent_id, referent}`（`referrer*` 为引用方，`referrer_object_id` 为引用所在子对象，`referent*` 为被引用对象；`source_id` 保留给媒体 ID） |
| `get_changes` | 只读，可放入 `batch`。必填 `{revision}`，返回当前 `revision`、`complete`、`created[]`、`removed[]`、`moved[]`、`renamed[]`、`touched[]` 和布尔标记 `project`、`folders`、`projection`。数组使用小写无花括号的主对象 GUID。Clip、Marker、Binding、Effect 槽位的变化计入所属主对象的 `touched`，主对象已删除时只需处理其 `removed` 记录 |
| 增量失效 | 加载身份不符、修订号早于日志保留范围或晚于当前值、五个集合合计超过 1000 个不同主对象时，`complete` 为 `false` 且五个列表均为空，调用方应全量刷新 |
| 保留视图命令 | `get_signal_chain`、`get_bus_hierarchy`、`get_unused_assets` 均基于对象注册表索引与局部字段组快照实现，不遍历全树 |
