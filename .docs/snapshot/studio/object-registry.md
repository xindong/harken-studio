# HarkenStudio 对象身份、注册表与查询规则

快照日期：2026-12-19。本文记录 Studio 工程对象的身份权威、寻址、引用角色、变更日志、原子批量与查询模块的现行规则，供后续开发对照；磁盘工程格式与引擎 wire 合同保持不变。

## 1. 对象身份与 ObjectRegistry 权威

每个打开的工程由 `ProjectData` 持有唯一一份 `ObjectRegistry`（`HarkenStudio/Source/Core/ObjectRegistry.h/.cpp`，编入 `harkenizer_core`），生命周期与工程一致，不做全局单例。

- **唯一身份**：创作期对象与子对象统一以 `QUuid`（对外输出为不带花括号的小写形式）作为唯一身份。内存中所有跨对象引用直接存 `QUuid`，序列化器不再进行临时编号翻译。
- **对象种类（`ObjectKind`）**：
  - `Item`：`ProjectItem`（`Sound`、`Container`、`Track`、`Segment`、`Layer`、`Bus`、`Action`、`Variable`、`Attenuation`、`Effect`、`Conversion`）。
  - 子对象：`Clip`、`Marker`、`Binding`、`Effect`（槽位条目）。子对象条目记录 `owner`（所属 `ProjectItem` 的 GUID）及 `item` 指针。
- **物理文件夹边界**：`PhysicalFolder` 直接对应磁盘目录，以桶内相对路径作为身份，不进入 `ObjectRegistry`。
- **封装约束**：`ProjectItem` 的 `guid_`、`name_`、`parent_`、`children_` 与 `ProjectData` 的分类容器均为受保护状态，只开放只读访问；结构写入只能通过 `ObjectRegistry` 原语进行：

| 原语 | 语义 |
|---|---|
| `create(type, name, guid = {})` | 创建未挂接对象；`guid` 为空时生成新 UUID，已被占用时返回空 |
| `attach(item, parent, index = -1)` | 挂接子节点并递归登记子树、子对象、对象引用与媒体引用 |
| `attachRoot(item, bucket, folder, index = -1)` | 挂接桶根对象并递归登记整棵子树 |
| `move(guid, newParent, index = -1)` | 移动对象并更新层级关系与变更日志 |
| `rename(guid, name)` | 校验并更新可调用名索引（`Action` / `Variable`）与根名索引 |
| `detach(guid)` | 递归注销整棵子树并返回所有权供撤销命令持有；撤销恢复时以原 GUID 重新 `attach` |
| `reorderChildren(parentGuid, orderedChildren)` | 调整同一父节点下的子对象顺序 |
| `touch(guid / guids)` | 声明对象内容变化：重提子对象、正向引用与媒体引用并记入日志 |
| `touchProject()` / `touchFolders(movedRoots)` / `touchAll()` | 记录工程级、目录级变更或强制越过日志地平线 |

- **内部索引**：
  - `guid -> ObjectEntry`：`O(1)` 查找对象与子对象。
  - `ProjectItem::Type -> std::vector<ProjectItem*>`：按类型枚举，删除时交换弹出维护位置表。
  - `(Action / Variable, name) -> guid`：全工程唯一可调用名索引。
  - `forwardRefs_` / `reverseRefs_`：对象间正向与反向引用。
  - `mediaFrom_` / `mediaOwners_` / `mediaRevision()`：Sound 到媒体 `sourceID`（uint32）的双向索引；仅在某个 `sourceID` 的“是否被引用”状态翻转时递增 `mediaRevision()`。
  - `instanceId()`：每次构造或 `loadFromProject` 分配单调递增的实例编号，供外部只读索引无信号识别工程重开或切换。
- **输出顺序**：`itemsOfType` 与引用索引的迭代顺序不代表工程顺序。凡是结果会被用户看到、写入打包产物或影响确定性的集合（引用方列表、Bus 输入与 Send 来源、变量消费者、打包 Bus 表、`list_actions` 等），一律用 `sortInTreeOrder` 排成工程树先序（桶顺序 → 桶内根顺序 → 子节点顺序），与全树遍历的顺序一致。

## 2. 寻址与命令参数约定

GUI、ActionManager、IPC、CLI 与 AI 助手共用同一套对象引用格式，唯一解析入口为 `ObjectRegistry::resolve(QStringView)`（`HarkenStudio/Source/Core/ObjectCommand.h/.cpp` 提供命令层封装）。对象名称禁止包含 `/`、`\`、`:`，三种写法互不歧义：

| 格式 | 判定规则 | 示例 | 说明 |
|---|---|---|---|
| GUID | 不含 `/` 与 `:` | `3f2a...-...` | 输入接受带花括号形式；输出统一为小写无花括号 |
| 工程路径 | 包含 `/`（仅支持 `/`） | `Layers/Footsteps/Grass` | 分类桶、物理目录、对象名逐级以 `/` 连接 |
| 类型:名称 | 包含 `:` | `Action:Play_Footstep`、`Variable:Speed` | 仅支持全工程名称唯一的 `Action` 与 `Variable` |

- **参数与响应约定**：
  - 字段名统一 `snake_case`。主对象参数为 `id`（多个为 `ids`），其他对象参数为 `<角色>_id`（如 `parent_id`、`target_id`、`child_id`、`bus_id`、`clip_id`、`binding_id`、`conversion_id`、`definition_id`）。
  - 创建类命令接受可选 `id`（UUID）用于批量编排；已被占用返回 `ID_IN_USE`。
  - 对象标准身份响应包含 `id`、`name`、`type`、`path`（子对象另含 `owner_id`）。
  - 非对象标识保留原语义：`source_id`、`platform_id`、`listener_id`、`audition_id`、`template_id`、`schema_id`、`seek_operation_id`；运行时诊断事件中的引擎对象 ID 显式命名为 `runtime_object_id` / `game_object_id`。
  - 列表与查询命令统一分页参数 `skip`（默认 `0`）、`take`（默认 `100`，范围 `1..1000`）、可选 `revision`；响应包含 `items`、`total`、`has_more`、`revision`。当请求 `revision` 与当前不一致时返回 `REVISION_CHANGED`。
  - 核心错误码集中定义于 `HarkenStudio/Source/Core/CommandErrors.h`：`NO_PROJECT_OPEN`、`INVALID_ARGUMENTS`、`INVALID_REFERENCE`、`OBJECT_NOT_FOUND`、`AMBIGUOUS_REFERENCE`、`ID_IN_USE`、`REVISION_CHANGED`、`NOT_BATCHABLE`、`BATCH_FAILED`。

## 3. 引用角色（`RefRole`）

全部对象引用由 `ObjectRegistry.cpp` 中的 `kRefFieldSpecs` 单表声明，统一驱动正向/反向索引提取、JSON 编解码以及删除对象时的引用清理与撤销恢复：

| 角色名 | 枚举 | 来源 | 目标类型 |
|---|---|---|---|
| `parent` | `RefRole::Parent` | `ProjectItem::parentRef` | Bus / 内容对象 |
| `output_bus` | `RefRole::OutputBus` | `VMixNode` / 字段组 `output.outputBusRef` | Bus |
| `send` | `RefRole::Send` | `VMixNode::sends` / 字段组 `send` | Bus |
| `sidechain` | `RefRole::Sidechain` | `VMixNode::sidechains` / 字段组 `sidechain` | Bus |
| `effect` | `RefRole::Effect` | `VMixNode::effects` / 字段组 `effects` | Effect |
| `attenuation` | `RefRole::Attenuation` | `VSpatial` / 字段组 `spatial.attenuationRef` | Attenuation |
| `conversion` | `RefRole::Conversion` | 字段组 `conversion.settingsRef` / 工程默认转换 | Conversion |
| `action_target` | `RefRole::ActionTarget` | `VActionStep`（Play / Stop / PostAction / Reset） | 内容对象 / Action / Container |
| `action_variable` | `RefRole::ActionVariable` | `VActionStep`（SetVariable） | Variable |
| `quantize_reference` | `RefRole::QuantizeReference` | `ActionQuantizeDef::referenceGuid` | 内容对象 |
| `binding_variable` | `RefRole::BindingVariable` | `ParameterBindingDef` / 调制绑定 | Variable |
| `selection_member` | `RefRole::SelectionMember` | Container 选择表与转换表 | 内容对象 / Binding / Action |
| `mixing_member` | `RefRole::MixingMember` | Container Match / Blend 轴变量 | Variable |
| `clip_target` | `RefRole::ClipTarget` | `VTrack` Timeline Clip 目标 | 内容对象 |
| `label` | `RefRole::Label` | `VariableSemantics` 标签引用 | Variable |

## 4. 变更日志与索引同步纪律

- `ObjectRegistry` 维护单调递增的 `revision()` 与容量为 `65536` 的环形变更日志 `journal_`。每次原语变更或 `touch` 递增 `revision` 并记录受影响的 GUID 与类别（`Created`、`Removed`、`Moved`、`Renamed`、`Touched`、`Project`、`Folders`）。
- 消费方调用 `changesSince(lastRevision)` 增量同步；当 `lastRevision < horizon_` 或 `lastRevision > revision_` 时返回 `complete = false`，此时执行全量重建（这是唯一允许的全量重建路径）。
- `ActionResult::authoringWriteSet` 为非 optional 的 `QSet<QUuid>`；`ActionManager::execute` 以及 `UndoRedoManager` 的撤销/重做按写集调用 `touch`。对象属性变更通知统一经 `ProjectManager::notifyItemPropertyChanged / notifyItemPropertyPreviewed / notifyBusChanged` 先 `touch` 再发信号。
- 保存跟踪（`ProjectItemSaveState`）、字段组派生视图（`FieldGroupDerivedView`）、媒体状态缓存（`MediaPool`）与搜索索引（`ObjectSearchIndex`）均消费 `ObjectRegistry` 变更日志或 `mediaRevision()`，**不得通过监听 `ProjectManager` 的 Qt 信号维护任何索引或缓存**。`Core` 层对 `ProjectManager` 信号的监听仅限运行时同步、实时预览、远程捕获与 UI 选择联动。

## 5. 原子批量（`batch`）

- 参数：`{commands: [{cmd, args}], label?}`。
- **准入**：仅允许只读命令与 `undoable == true` 的写命令；不可批量命令或嵌套 `batch` 在预检阶段直接返回 `NOT_BATCHABLE`，参数校验失败返回 `INVALID_ARGUMENTS`，不做任何变更。
- **执行与回滚**：通过 `UndoRedoManager::beginMacro(label)` 暂存顶层宏（不提前清空 redo 栈）。全部成功时 `endMacro()` 合并为单次撤销并返回 `results` 与 `revision`；任一步失败时调用 `cancelMacro()` 逆序撤销已执行步骤、同步写集 `touch`、保持原 redo 栈不变，并返回 `BATCH_FAILED`（附带失败步骤的 `index`、`command`、`error` 与已执行 `results`）。

## 6. 对象查询与全文检索（`ObjectQuery/`）

`HarkenStudio/Source/ObjectQuery/` 编入 `harken_studio_core`，仅依赖 `ObjectRegistry` 与共用文档生成函数 `buildObjectDocument`（与 `get_item_info` 输出一致），不维护手工字段表：

- **`query_objects`**（只读、分页）：
  - 参数：`{from?, types?, navigate?, where?, order_by?, select?, skip?, take?, revision?}`。
  - 执行顺序：
    1. 起始集合（`from` 省略时为全工程注册对象）与 `types` 类型过滤；
    2. 依次执行 `navigate` 图导航（`children`、`descendants`、`parent`、`ancestors`、`references_from`、`references_to`，后两者支持 `roles` 过滤，每步去重）；
    3. 内置字段 `where` 过滤（`id`、`name`、`type`、`path`、`notes`、`owner_id`）；
    4. 仅对剩余候选调用 `buildObjectDocument` 执行 JSON Pointer（以 `/` 开头，指向 `get_item_info` 文档，如 `/components/mixnode/volume`）`where` 过滤；
    5. 按 `order_by`（默认 `path` 升序）局部排序并分页，按 `select`（默认 `id / name / type / path`，子对象含 `owner_id`）投影。
  - 操作符：`eq`、`ne`、`lt`、`le`、`gt`、`ge`、`in`、`contains`、`starts_with`、`ends_with`、`exists`。
- **`search_objects`**（只读、分页）：
  - 参数：`{text, types?, skip?, take?, revision?}`。
  - 在内存中维护三元组倒排索引，覆盖对象 `name`、`path`、`notes` 与 Sound 的 `sourcePath`；查询时按 `instanceId()` 与 `changesSince` 惰性增量更新（超过删除阈值时自动压缩重建），不监听信号。
  - 排序优先级：完全匹配 > 前缀匹配 > 子串匹配 > 三元组相似度，同分按 `path` 与 GUID 确定性排序。
- **`get_references`**（只读、分页）：
  - 参数：`{id, direction?: "to" | "from" | "both", roles?, skip?, take?, revision?}`。
  - 直读 `ObjectRegistry::referencesFrom` / `referencesTo`（支持对象与子对象），按确定性顺序分页返回 `{direction, role, referrer_id, referrer, referrer_object_id?, referent_id, referent}`（`referrer*` 为引用方，`referrer_object_id` 为引用所在子对象；`referent*` 为被引用对象。不使用 `source_id`，它保留为媒体 ID）。
- **保留视图命令**：`get_signal_chain`、`get_bus_hierarchy`、`get_unused_assets` 均基于 `ObjectRegistry` 的对象/引用/媒体索引与局部字段组快照实现，不做全树遍历。
