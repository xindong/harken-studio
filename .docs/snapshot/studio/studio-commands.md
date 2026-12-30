# Studio 命令速查

HarkenStudioCLI 的 `commands <命令名>` 显示参数与限制。连接运行中的 Studio 后，目录还包括桌面命令。

## 共享命令

| 任务 | 常用入口 |
|---|---|
| 命令发现 | `list_commands`、`get_command_schema` |
| 工程与模板 | `list_project_templates`、`create_project`、`open_project`、`get_project_info`、`save_project`、`close_project` |
| 平台与语言 | `list_project_platforms`、`apply_project_platforms`、`set_global_max_voice_instances`、`list_project_languages`、`set_project_languages` |
| 对象与层级 | `list_items`、`get_item_info`、`create_item`、`create_parent`、`move_item`、`rename_item`、`delete_item` |
| 查询与引用 | `query_objects`、`search_objects`、`get_references`、`get_changes`、`get_signal_chain`、`get_bus_hierarchy`、`get_unused_assets` |
| 字段与继承 | `get_inspector_schema`、`set_item_property`、`set_field_group_field`、`set_field_group_mode`、`rebuild_field_group_local` |
| 音频资源 | `list_audio_resources`、`import_audio_resources`、`import_audio_files`、`relink_audio_resource`、`restore_audio_resource` |
| 转换对象 | `create_conversion`、`set_conversion_fields`、`set_object_conversion`、`get_effective_conversion`、`convert`、`get_conversion_results` |
| 容器与时间线 | `get_container_info`、`add_child_to_container`、`reorder_container_children`、`set_item_property`、`move_track_clips` |
| Action 与绑定 | `create_action`、`get_action_definition`、`set_binding`、`remove_binding`、`reorder_bindings` |
| 总线与效果 | `get_bus_properties`、`move_bus`、`replace_field_group_sends`、`replace_field_group_sidechains`、`replace_field_group_effects` |
| 编辑、批量与撤销 | `copy_item`、`paste_item`、`paste_properties`、`duplicate_items`、`batch`、`undo`、`redo` |
| 试听 | `get_preview_context`、`set_preview_context`、`audition_play`、`audition_get_state`、`audition_stop`、`audition_reset`、`audition_set_position`、`audition_get_seek_status` |
| 播放与定位 | `post_action`、`post_action_3d`、`seek_action`、`query_seek_action`、`release_seek_action`、`stop_action` |
| 观测与诊断 | `get_engine_snapshot`、`get_metering_snapshot`、`get_exec_errors`、`clear_exec_errors`、`compare_files` |
| 包加载 | `load_pack`、`list_packs`、`unload_pack` |
| 会话打包 | `get_pack_export_settings`、`get_pack_export_selection`、`validate_pack_build_readiness`、`export_pack`、`get_pack_build_status`、`cancel_pack_build` |

### 对象与参数

| 查询或修改 | 输入与结果 |
|---|---|
| 对象定位 | 所有命令统一使用对象引用（GUID、`/` 分隔工程路径，或 `Action:名称` / `Variable:名称`），主对象参数名为 `id`，关联对象为 `<角色>_id`。标准响应返回 `{id, name, type, path}`（子对象另含 `owner_id`）。超过 9007199254740991 的 64 位播放句柄用十进制字符串传入 |
| 分页与修订令牌 | 列表与查询命令接收 `skip`（默认 `0`）、`take`（默认 `100`，上限 `1000`）和可选 `revision`，返回 `{items, total, has_more, revision}`。与 `get_project_info` 共用不透明字符串令牌，只能原样回传或判等。格式非法返回 `INVALID_ARGUMENTS`，翻页时工程变化或重新加载返回 `REVISION_CHANGED` |
| 增量刷新 | 只读命令 `get_changes {revision}` 返回当前令牌、五组主对象 GUID（`created`、`removed`、`moved`、`renamed`、`touched`）和 `project`、`folders`、`projection` 标记。子对象变化计入所属主对象。加载不符、修订超出日志区间或超过 1000 个不同主对象时返回 `complete: false` 和空列表，需全量刷新 |
| 查询与全文搜索 | `query_objects` 按起始集合、类型、图导航、内置字段或 `get_item_info` 的 JSON Pointer 过滤并分页；`search_objects` 对名称、路径、备注与当前源文件名做内存三元组检索；`get_references` 直接查询正向与反向引用 |
| 原子批量 | `batch` 接收 `{commands: [{cmd, args}], label?, revision?}`，仅允许只读命令与 `undoable` 写命令且禁止嵌套。成功合为一次撤销并返回 `results` 和新令牌。任一步失败即逆序回滚并返回 `BATCH_FAILED`，包括目标已删除导致的 `OBJECT_NOT_FOUND`。创建类命令支持预指定 `id`（冲突返回 `ID_IN_USE`） |
| 批量前置条件 | 提供令牌时，加载不符或变更日志不完整会在执行前返回 `REVISION_CHANGED`。若实际写入与期间变更涉及相同主对象、双方都改了工程设置或双方都改了文件夹，整批回滚并返回 `REVISION_CHANGED`、`conflicts` 和当前令牌。仅用作决策依据的只读对象不受保护 |
| 工程占用 | CLI 打开或创建工程遇到锁冲突时返回 `PROJECT_IN_USE`，握手成功时附 `occupant: {role, pid}`。角色为 `editor`、`cli` 或 `build`，仅编辑器接受激活 |
| 未保存状态 | `get_project_state` 返回的 `is_dirty` 仅表示"保存会写出或放弃会回滚的内容"（工程文档、对象文档、文件夹状态及未提交源文件操作的净变化）。后台扫描、波形生成和 `export_pack` 不改变 `is_dirty`，无头会话打包后可直接 `exit` |
| 字段组 | `set_field_group_field` 指定 `definition_id`、`group`、`field`、`value`。共享值使用 Shared 作用域，平台覆盖使用工程平台 UUID |
| Voice Limit | `set_item_property` 编辑 `ignoreParentVoiceLimit`、整组 `voiceLimit` 或其成员 `voiceLimitEnabled`、`voiceLimitMaxInstances`、`voiceLimitScope`、`voiceLimitBehavior`。平台覆盖以整组为单位，只能对 `voiceLimit` 清除，`ignoreParentVoiceLimit` 不接受 `platform_ids`。工程上限用 `set_global_max_voice_instances`，`get_project_info` 的 `global_max_voice_instances` 返回各平台当前值 |
| 引擎发声容量 | `init_engine` 的 `max_voices` 默认为 0，按需扩容。设为非零且小于预览平台的 Global Max Voice Instances 时，试听无法开始 |
| 属性与绑定 | `get_inspector_schema` 按 `schema_id` 查可绑定字段，无需打开 Inspector。将字段提供的绑定参数补入变量引用 `variable_id` 后交给 `set_binding` |
| Variable | `kind` 为 0（Step）或 1（Smooth）。改范围用 `range_policy` 选择 `stretch` 或 `fix`。Label 的索引为 `anchor`，改名时保留原 `id` |
| 批量导入 | `import_audio_resources` 导入文件资源。`import_audio_files` 通过 `parent_id` 指定容器、Sound 或输出 Bus，省略则导入根，并可传 `ids` 预指定新建对象 GUID。Sound 目标可用 `language` 指定组，`entry_id` 指定具体引用行并确定语言组。部分失败时结果仍含成功项 |
| 恢复文件 | `relink_audio_resource` 用 `source_id` 和 `file` 写回原路径；`batch_replace_media` 按 `source_id` 整批原子替换源文件（任一项失败则全部不改动），两者均支持撤销、保存与放弃回滚。`restore_audio_resource` 用已有 `source_id` 改名恢复 `missing_id` 并重定向缺失引用 |
| 转换与比较 | `convert`（主对象 `id`）生成转换产物，`set_object_conversion` 使用 `id` 与 `conversion_id`，`get_conversion_results` 只读已有结果。`compare_files` 按字节比较两个文件，返回长度是否相同、比较字节数和差异字节数 |
| 时间线 | `move_track_clips` 的 `moves` 每项指定 `source_track_id`、`destination_track_id`、`clip_id` 和目标起点。跨轨限同一 Segment，保留片段 GUID，一批一次撤销。片段与标记的位置从 Entry 数起，可为负，Time Base 为 Musical 的 Segment 用 tick，其余用纳秒。片段长度始终用纳秒 |
| 速度与起止 | Segment 的 `time` 接受 `tempo`、`timeSignature`、`base`（Absolute / Musical）中的一项或多项。`markers` 写入 Entry 与 Exit，写入其他 Entry 位置等于移动 0 点，改动 Exit 后不再跟随内容，`exitFollowsContent` 恢复。Segment 内的 Track 没有标记，写入返回 `PART_HAS_NO_MARKERS` |
| 交接规则 | `transitions` 整表替换，`source` 与 `target` 为 `Any`、`None` 或子对象 GUID，省略 `exitAt` 表示随所在位置取默认值。不使用规则表的 Container 返回 `TRANSITIONS_UNUSED`，改动固定或用不上的字段返回 `TRANSITION_FIELD_LOCKED`。`get_item_info` 的 `effective_transitions` 给出生效值，`locked` 与 `unused` 列出对应字段 |
| 声部 | `get_item_info` 对 Segment 内的 Track 与 Container 返回 `owning_segment_id`。对象进出 Segment 的换算与界面相同 |

### 播放与异步结果

| 操作 | 如何判断结果 |
|---|---|
| 试听上下文 | `set_preview_context` 可单独设置 `platform_id`、`language` 或 `media_mode`（Original / Converted）。未传项保持不变，返回完整选择 |
| 发起播放或重置 | 工程尚未同步，或目标的转换声音尚未就绪时返回 `RUNTIME_SYNC_PENDING`，操作未提交。CLI 等待就绪，等待中工程切换则失败。已有实例的停止与定位不受此限制 |
| 试听起点 | `audition_play` 的 `sample_position` 指定从哪里开始，只用于 Segment 与 Track。声部不单独试听，返回 `PLAY_FAILED` 与所属 Segment 的 `segment_id` |
| 试听定位 | `audition_set_position` 使用 `audition_id` 和采样位置 `sample_position`。音乐从 Entry 数起，弱起为负，Sound 按源文件位置计算。按 `audition_seek_request_id` 查询最终 applied / failed，保留最近 128 条已完成请求 |
| Action 定位 | `seek_action` 使用 `action_handle` 和毫秒位置 `position`，起算点与试听定位相同。`is_relative` 为真时按有符号偏移量定位。用 `seek_operation_id` 查询完成状态，结束后释放记录 |
| 停止试听 | 省略 `audition_id` 会停止全部非原文件试听。stopping 表示仍在停止，stop_failed 时实例保留，可重试。用 `audition_get_state` 确认目标实例消失 |
| 执行错误 | `get_exec_errors` 读取后保留记录。`clear_exec_errors` 才会清除，两者均可用 `domain` 限定范围 |
| 加载已发布包 | 仅在未打开工程的会话中可用。先加载 Init 再加载内容包，卸载 Init 会卸载整个集合 |
| 会话打包 | `export_pack` 的 `platform_id` 和 `platform_ids` 互斥，数组非空且不重复；指定 `action_name` 时不可同时启用 `all` 或 `clean_redundant`。启动返回 `async: true`、`run_id` 和 `operation`（含 `status_args`、`cancel_args`），CLI 默认等待终态，`shell --no-wait` 原样返回句柄。打包期间写命令返回 `PACK_BUILD_IN_PROGRESS` |
| 打包设置与选择 | `get_pack_export_settings` 返回工程级打包设置：`pack_build_output_dir`、`pack_build_output_root`、`pack_file_extension`、`auto_clean_redundant_exports`、`project_data_export`、`pack_metadata_export` 与 `waveform_export: {enabled, path, root}`（`path` 为设置原值、`root` 为解析后的绝对路径）。只读命令 `get_pack_export_selection {ids?}` 读回 `.user/pack-export-selection.json` 中的个人 Publisher 平台选择（`current_platform_id`、`selected_platform_ids`）与 `action_targeting`（`{id, all_platforms, platform_ids, language?, explicit}`）；省略 `ids` 只返回显式设置过的 Action，传入 `ids` 返回每个请求 Action 的生效值（默认项 `explicit: false`）。个人选择不计入修订令牌，也不出现在 `get_changes` 中 |
| 打包状态与取消 | `get_pack_build_status {run_id?}` 返回 `run_id`、`origin`（`editor` / `command`）、`state`（`running` / `succeeded` / `failed` / `canceled`）、`in_progress`、`progress`、`message` 和 `result`；省略编号时返回当前或最近结束运行，均无时 `state` 为空，关闭或切换工程后清空历史运行。`cancel_pack_build {run_id}` 必填编号，仅取消当前运行，对最近结束运行返回其终态；桌面取消按钮会取消当前运行（含命令发起）。未知或已清空编号返回 `RUN_NOT_FOUND`（超 9007199254740991 用十进制字符串）；写盘前输出受阻时 `state` 为 `failed`，`result` 含 `OUTPUT_NOT_WRITABLE` 和 `blocked_paths` |

## 桌面命令

| 任务 | 常用入口 |
|---|---|
| 选择与画布 | `select_item`、`select_bus`、`select_folder`、`get_blueprint`、`connect_nodes`、`disconnect_nodes` |
| 布局与面板 | `get_layout_state`、`switch_layout`、`reset_layout`、`list_panels`、`get_panel_rect` |
| 窗口与控件 | `list_ui_windows`、`get_ui_tree`、`find_widget`、`get_widget_value`、`set_widget_value` |
| 界面操作 | `click_widget`、`key_press`、`open_context_menu`、`trigger_menu_action`，排队结果用 `get_ui_operation` 查询 |
| 对话框 | `list_open_dialogs`、`answer_dialog`，可用响应取决于当前对话框 |

### 窗口与控件定位

| 情况 | 识别与处理 |
|---|---|
| 面板 | `list_panels` 提供名称、类型和标题。查询几何位置时同名返回 `AMBIGUOUS_PANEL`，隐藏返回 `PANEL_NOT_VISIBLE` |
| 找控件 | `find_widget` 可按名称、文字、类型和范围查找。`name` 须唯一，同名返回 `AMBIGUOUS_WIDGET` 和候选项，可用 `scope_widget_id` 限定子树 |
| 同名或匿名控件 | `widget_id` 与 `name` 二选一。控件销毁后 ID 失效，即使重建同名控件也须重新查找 |
| 写入值 | `set_widget_value` 检查控件类型、范围、可见、启用和只读状态，返回实际状态 |
| 排队操作 | 按 `operation_id` 查询，单会话保留最近 256 条完成记录。操作完成仅表示界面已响应，导出等后续任务需另查结果 |
| 对话框 | 只能选择当前对话框列出的响应。无效响应报错，对话框保持打开 |

## Hub 使用的启动接口

| Studio 参数 | Hub 的使用条件 | 结果 |
|---|---|---|
| `--project <path>` | 所有版本 | 打开工程 |
| `--create-project --project-name <name> --project-location <dir>` | 0.7.0 及以上 | 在指定位置创建同名工程目录 |
| `--list-templates --json` | 高于 0.9.4 | 列出可用模板的 ID、名称与说明 |
| `--project-template-id <id>` | 高于 0.9.4，配合创建工程 | 按模板创建，模板不可用时失败 |
| `--version --json` | 登记或刷新本地版本 | 返回产品、版本、构建标识与渠道 |
