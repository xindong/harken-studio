# Studio 命令速查

HarkenStudioCLI 的 `commands <命令名>` 显示参数与限制。连接运行中的 Studio 后，目录还包括桌面命令。

## 共享命令

| 任务 | 常用入口 |
|---|---|
| 命令发现 | `list_commands`、`get_command_schema` |
| 工程与模板 | `list_project_templates`、`create_project`、`open_project`、`get_project_info`、`save_project`、`close_project` |
| 平台与语言 | `list_project_platforms`、`apply_project_platforms`、`list_project_languages`、`set_project_languages` |
| 对象与层级 | `list_items`、`get_item_info`、`create_item`、`create_parent`、`move_item`、`rename_item`、`delete_item` |
| 字段与继承 | `get_inspector_schema`、`set_item_property`、`set_field_group_field`、`set_field_group_mode`、`rebuild_field_group_local` |
| 音频资源 | `list_audio_resources`、`import_audio_resources`、`import_audio_files`、`relink_audio_resource`、`restore_audio_resource` |
| 转换预设 | `create_conversion`、`set_conversion_fields`、`set_object_conversion`、`get_effective_conversion`、`convert`、`get_conversion_results` |
| 容器与时间线 | `get_container_info`、`add_child_to_container`、`reorder_container_children`、`set_item_property`、`move_track_clips` |
| Action 与绑定 | `create_action`、`get_action_definition`、`set_binding`、`remove_binding`、`reorder_bindings` |
| 总线与效果 | `get_bus_properties`、`move_bus`、`replace_field_group_sends`、`replace_field_group_sidechains`、`replace_field_group_effects` |
| 编辑与撤销 | `copy_item`、`paste_item`、`paste_properties`、`duplicate_items`、`undo`、`redo` |
| 试听 | `get_preview_context`、`set_preview_context`、`audition_play`、`audition_get_state`、`audition_stop`、`audition_reset`、`audition_set_position`、`audition_get_seek_status` |
| 播放与定位 | `post_action`、`post_action_3d`、`seek_action`、`query_seek_action`、`release_seek_action`、`stop_action` |
| 观测与诊断 | `get_engine_snapshot`、`get_metering_snapshot`、`get_exec_errors`、`clear_exec_errors`、`compare_files` |
| 包加载 | `load_pack`、`list_packs`、`unload_pack` |
| 会话打包 | `validate_pack_build_readiness`、`export_pack`、`get_pack_build_status`、`cancel_pack_build` |

### 对象与参数

| 查询或修改 | 输入与结果 |
|---|---|
| 对象定位 | `get_item_info` 用 `object_id` 或 `path`。创作句柄、定义 GUID 与播放实例句柄不能互换。超过 9007199254740991 的 64 位播放句柄用十进制字符串传入 |
| 字段组 | `set_field_group_field` 指定 `definition_guid`、`group`、`field`、`value`。共享值使用 Shared 作用域，平台覆盖使用工程平台 UUID |
| 属性与绑定 | `get_inspector_schema` 按 `schema_id` 查可绑定字段，无需打开 Inspector。将字段提供的绑定参数补入变量 GUID 后交给 `set_binding` |
| Variable | `kind` 为 0（Step）或 1（Smooth）。改范围用 `range_policy` 选择 `stretch` 或 `fix`。Label 的索引为 `anchor`，改名时保留原 `id` |
| 批量导入 | `import_audio_resources` 导入文件资源。`import_audio_files` 通过 `target_container_id` 指定容器、Sound 或输出 Bus，省略则导入根。Sound 目标可用 `language` 指定组，`entry_id` 指定具体引用行并确定语言组。部分失败时结果仍含成功项 |
| 恢复文件 | `relink_audio_resource` 用 `source_id` 和 `file` 写回原路径。`restore_audio_resource` 用已有 `source_id` 改名恢复 `missing_id` 并重定向缺失引用 |
| 转换与比较 | `convert` 生成转换产物，`get_conversion_results` 只读已有结果。`compare_files` 按字节比较两个文件，返回长度是否相同、比较字节数和差异字节数 |
| 时间线 | `move_track_clips` 的 `moves` 每项指定源轨、目标轨、片段 GUID 和目标起点。跨轨限同一 Segment，保留片段 GUID，一批一次撤销。音乐时间用 tick，绝对时间用纳秒 |

### 播放与异步结果

| 操作 | 如何判断结果 |
|---|---|
| 试听上下文 | `set_preview_context` 可单独设置 `platform_id`、`language` 或 `media_mode`（Original / Converted）。未传项保持不变，返回完整选择 |
| 发起播放或重置 | 工程尚未同步时返回 `RUNTIME_SYNC_PENDING`，操作未提交。CLI 等待就绪，等待中工程切换则失败。已有实例的停止与定位不受此限制 |
| 试听定位 | `audition_set_position` 使用 `auditionID` 和采样位置 `samplePosition`。按 `audition_seek_request_id` 查询最终 applied / failed，保留最近 128 条已完成请求 |
| Action 定位 | `seek_action` 使用 `action_handle` 和毫秒位置 `position`。`is_relative` 为真时按有符号偏移量定位。用 `seek_operation_id` 查询完成状态，结束后释放记录 |
| 停止试听 | 省略 `auditionID` 会停止全部非原文件试听。stopping 表示仍在停止，stop_failed 时实例保留，可重试。用 `audition_get_state` 确认目标实例消失 |
| 执行错误 | `get_exec_errors` 读取后保留记录。`clear_exec_errors` 才会清除，两者均可用 `domain` 限定范围 |
| 加载已发布包 | 仅在未打开工程的会话中可用。先加载 Init 再加载内容包，卸载 Init 会卸载整个集合 |
| 会话导出 | `export_pack` 的 `platform_id` 和 `platform_ids` 互斥，数组非空且不重复。指定 `action_name` 时不可同时启用 `all` 或 `clean_redundant`。提交后查询构建状态，CLI 自动等待终态 |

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
