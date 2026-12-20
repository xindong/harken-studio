# HarkenStudio 命令接口

快照日期：2026-11-24。Studio 与独立 [HarkenStudioCLI](studioCLI-commands.md) 共享工程、创作、资源处理、撤销、保存及打包命令；Studio 额外提供窗口、选择、布局与控件命令。

## 产品边界

可保存的工程创作与验证使用共享命令独立完成，包含模板、工程设置、物理目录、资源文件、对象层级、时间线、参数绑定与发布。仅依赖窗口和控件的交互属于桌面扩展。具体命令与验收流程见 [独立搭建工程的验收基准](studioCLI-commands.md#独立搭建工程的验收基准)。

| 层次 | Studio | StudioCLI |
|---|---|---|
| 共享业务 | 通过 `--shell` 同进程输入、StudioCLI 实例模式或本地 TCP IPC 调用 | 通过 `exec`、`run`、`shell` 独立执行或操作指定实例 |
| 桌面状态 | 当前窗口、面板、选择、画布及桌面会话 | `--instance <id>` 使用目标 Studio 的 GUI 上下文 |
| 工程归属 | 当前桌面会话 | 独立会话，或通过 `--instance` 操作已有桌面会话 |
| 运行入口 | `HarkenStudio.exe --project <path>` | `HarkenStudioCLI.exe`，macOS 为 `HarkenStudioCLI` |
| 打包 | `export_pack` 使用当前内存工程 | 同一 `export_pack`，另有读取已保存工程的 `build` |

终端入口由 HarkenStudioCLI 提供：`instances` 列出存活 Studio 的版本与可用性，`--instance <id>` 将 `commands/exec/run/shell` 交给同软件版本的目标实例。Studio 正常启动即可接受实例命令，无需附带终端窗口。共享命令的名称、参数描述与业务实现相同；CLI 等待共享异步作业完成，GUI 事件保留排队结果与状态查询语义。

## Studio 同进程 shell

PowerShell 中先让父终端等待 GUI 程序：

```powershell
Start-Process .\HarkenStudio.exe -NoNewWindow -Wait -ArgumentList '--project "GameAudio/GameAudio.hsp" --shell'
```

出现 `harken>` 后输入：

```text
help
help --search widget --read-only
commands list_ui_windows
create_action {"name":"PlayFootstep"}
list_ui_windows
save_project
exit
```

`--shell` 在 GUI 就绪后持续读取标准输入，使用现有 shell 语法、命令目录、参数验证和分发器。命令在 GUI 线程操作同一个内存工程、撤销栈和界面，不连接本地命名管道或 TCP 服务。共享异步作业等待完成，GUI 事件返回排队身份供后续查询。普通 GUI 启动不读取 stdin，也不创建终端窗口。

`help` 显示会话指南和按分类整理的实际命令目录，包含当前 GUI 扩展；`help <name>`、`commands <name>`、`<name> --help` 显示完整参数说明，不执行操作。`help` 与 `commands` 支持组合 `--search <text>`、`--category <name>`、`--read-only`，无需离开 shell；`help exit` 解释当前会话的退出行为。帮助文本与独立 CLI 共用格式，执行示例使用当前 shell 的直接命令语法。

输入或输出重定向时自动输出逐行 UTF-8 JSON，也可用 `--json` 强制启用；响应包含 `protocolVersion`。每读完一行即执行并刷新 stdout，无需等待 EOF。提示符仅向交互终端的 stderr 输出。`--help`、`--shell --help` 和 `--version [--json]` 可在不打开 GUI 的情况下查询入口及版本。

Studio `--shell` 在后台写出响应，单个待发送响应最多 64 MiB；控制端停止读取时，GUI 和实例命令仍可响应，后续 shell 命令等待输出排空后再执行。断管道、中断或 300 秒写出超时会结束 shell 并保留 GUI；成功退出时，最终响应最多等待写出 5 秒，随后完成退出。

`exit` 请求退出当前 Studio 进程，GUI 同时关闭；有未保存修改时返回 `UNSAVED_CHANGES` 并继续接受输入，可先 `save_project`，或明确 `exit --discard` 放弃修改后退出。EOF（输入流结束）也请求退出 Studio，有未保存修改时使用正常 GUI 关闭确认，取消关闭会保留工程。关闭 GUI 与 shell 退出共用工程清理流程，放弃未提交的源文件变更并释放运行时和工程锁；即使 stdin 仍打开或只有未结束的一行，输入等待也会终止。

GUI 因导出等状态拒绝退出时，返回关闭失败并继续原 shell 会话；同一次输入已经读入的后续命令会保留，不重新创建读取线程或丢弃输入缓冲。

`--shell` 要求已有终端或有效的 stdin/stdout 重定向，并提供 `--project`、`--create-project` 或有效的 `--last`。不会额外分配终端黑框。Windows 的 PowerShell 和 CMD 直接启动 GUI 可执行文件会立即返回提示符，父 shell 与 Studio 会竞争终端输入；`--shell` 无法改变父进程的等待策略。PowerShell 使用上述 `Start-Process -NoNewWindow -Wait`；CMD 使用 `start "" /wait HarkenStudio.exe --project "GameAudio/GameAudio.hsp" --shell`。外部程序直接建立隐藏的 stdin/stdout 管道即可。

Studio 在交互会话期间启用逐行输入与回显，退出后恢复原终端模式。关闭 GUI 会退出 Studio 并归还父终端；PowerShell 的 Ctrl+C 也可能取消 `Start-Process` 的等待，使父 shell 提前恢复读取，因此不要把它当作只取消 Studio 命令的快捷键。需要持续操作已经运行的 Studio 时，可使用 `HarkenStudioCLI shell --instance <id>`；该会话的 `exit` 退出 StudioCLI 自己，目标 Studio 属于另一个进程。

工程已被其他实例打开时，`--shell` 返回错误，不把输入悄悄转发到已有实例；这种场景使用 `HarkenStudioCLI --instance <id>`。启动失败通过结构化错误返回；需要格式升级的工程先正常打开并完成升级，再启动 shell。

## 发现与调用

推荐终端用法：

```text
HarkenStudioCLI instances --json
HarkenStudioCLI --instance <id> commands
HarkenStudioCLI --instance <id> exec list_ui_windows --json
```

实例连接使用当前用户的独立本地端点，执行握手检查版本，不依赖固定 TCP 端口。旧 TCP 接口继续默认监听 `127.0.0.1:9527`。请求为换行分隔的 UTF-8 JSON：

```json
{"cmd":"list_commands","args":{},"request_id":"catalog"}
{"cmd":"get_command_schema","args":{"command":"import_audio_files"}}
```

`list_commands` 返回当前宿主实际支持的目录，`get_command_schema` 查询单条契约；工程选择器状态下也可调用。成功响应为 `status: "ok"` 与 `result`，错误为 `status: "error"`、`code`、`message`。提供 `request_id` 时会原样回传。连接可先发送 `set_channel_role`，参数 `{"role":"command"}`，避免接收广播事件。

目录项包含 `command`、`description`、`category`、`scope`、`readOnly`、`requiresDesktop`、`parameters`、`inputSchema` 和 `schemaSource`。`scope` 区分共享与桌面宿主能力；`requiresDesktop` 进一步表明是否需要实际窗口。所有公开命令的 `schemaSource` 均为 `declared`。无参数命令也明确声明空对象，并拒绝多余参数。

未实现、废弃的运行时桥接口在两端一致不注册，描述及执行均返回 `UNKNOWN_COMMAND`。不再把这些接口算作 Studio 的 GUI 扩展。内置 AI 工具开放策略仍是独立约束，不能据此推断底层业务能力。

参数契约由共享 `CommandSchemas` 与桌面 `DesktopCommandSchemas` 定义，发现接口、普通 IPC、CLI 和 AI 使用同一份规则。执行前递归检查必填项、类型、枚举、范围、互斥形状及嵌套对象/数组；不把字符串、布尔值或小数静默转成默认数值。错误返回 `INVALID_ARGUMENTS`，消息定位参数路径。对象存在性、工程状态和业务语义继续由相应处理器检查。只读属性显式声明，不按命令名前缀猜测。

完整目录以运行产物的 `list_commands` 为准。共享项在两种宿主必须逐字段相同，此约束由通用回归检测保护。

本轮新增共享 `audition_get_seek_status`，公开目录以运行产物为准，全部声明参数契约；真实桌面会话与独立 CLI 的共享描述逐字段相同。

仓库 [PowerShell 客户端](../../../.scripts/studio/harken_ipc.ps1) 可调用：

```powershell
& .\.scripts\studio\harken_ipc.ps1 -Command list_commands
& .\.scripts\studio\harken_ipc.ps1 -Command get_command_schema -ArgsJson '{"command":"set_bus_volume_db"}'
```

## 共享业务组织

沿用 `动词_对象` 的命令标识，按目录 `category` 浏览；工程身份、运行时身份与 GUI 选择显式区分。

| 任务 | 共享入口与语义 |
|---|---|
| 工程生命周期 | `create_project`、`open_project`、`save_project`、`close_project`；创建要求目标目录不存在，不覆盖现有工程 |
| 工程状态 | `get_project_info`；包含 `project_open`、`closing`，打开成功返回相同工程信息 |
| 内容创作 | 对象、容器、Action、字段组、平台、语言命令共用工程模型与校验 |
| 批量音频导入 | `import_audio_files`；接收 `files` 和可选 `parent_id`，不接收画布坐标；部分失败返回错误并保留成功项和计数 |
| 总线增益 | `set_bus_volume_db(id, db)` 修改总线增益；`set_output_bus_gain(id, db)` 修改总线输出增益，`get_output_bus_gain` 读回；不更换目的地 |
| 总线静音与独奏 | `set_bus_mute(id, mute)`、`set_bus_solo(id, solo)`；布尔参数须显式提供 |
| 总线 Receive | `get_bus_properties(id)` 的 `receives` 返回当前试听平台的有效来源、创作句柄、dB 电平、Send 类型与 `duckTarget` |
| 可播放定义输出 | 使用字段组 `outputBusRef`、`outputBusVolume`；Bus 层级使用 `move_bus` 与层级查询 |
| 引擎与播放 | `init_engine`、`shutdown_engine`、`start_output`、`stop_output`、`post_action`；与 CLI 顶层创建工程的 `init` 区分 |
| 播放与重置就绪 | AudioEngine 对对象试听、Action 播放和容器重置统一检查当前创作版本；GUI 试听在同步期间排队，完成后校验项目、运行时与目标身份。`post_action/post_action_3d/audition_play/audition_reset` 在共享分发器复用检查，未就绪返回 `RUNTIME_SYNC_PENDING` 且不提交操作；三种 CLI 会话等待，工程改变时拒绝继续原请求。GUI 重置未就绪时明确拒绝；已有实例的停止、定位与原始音频试听不受该等待限制 |
| 试听定位 | `audition_set_position` 返回同一请求的异步完成协议；`audition_get_seek_status(audition_seek_request_id)` 查询最终 `applied/failed`。CLI 等待终态后才响应 |
| 试听上下文 | `get_preview_context`、`set_preview_context` 读写工具栏的当前平台、语言及 Original／Converted 媒体模式。写入可指定 `platform_id`、`language`、`media_mode` 中的一项或多项，两条命令均返回完整选择。偏好按工程保存在本机 |
| 试听停止 | `audition_stop` 停止指定实例，省略 ID 时停止所有非 RawFile 试听。返回 `state: stopping/stopped/stop_failed`，请求被接受不代表淡出完成；`audition_get_state` 逐实例返回 `stop_state: none/pending/stopping/failed` 和 `stop_result`，真正结束后移除实例。同名 Action 的实例分别列出。背压会有限重试，失败保留实例供再次停止；重复请求不重启淡出 |
| 音频转换 | Conversion 预设按源文件大小匹配一行采样率、格式和质量。`convert` 同步生成其引用 Source 的转换缓存，`get_conversion_results` 只读现有结果 |
| 保存与打包 | `save_project`、`export_pack`；与桌面使用相同工程格式、校验和 `ProjectPackBuildService` |
| 文件比较 | `compare_files(reference_path, candidate_path)` 按字节比较，不解码音频；返回 `identical`、`compared_bytes`、`different_bytes`、`length_match` |
| 执行错误 | `get_exec_errors` 只读；清空使用 `clear_exec_errors`，可指定 domain |
| 衰减距离缩放 | `get_attenuation_distance_scaling` 默认读取 Shared，可用 `platform_id` 查询平台覆盖后的有效值 |

试听定位查询保留全部进行中的请求和最近 128 条完成记录，超出保留范围返回 `NOT_FOUND`。引擎关闭或原生定位失败也生成可查询的失败终态。附加 CLI 超时/中断只停止等待，定位仍可能完成；应使用返回的请求身份查询结果，不能把 `accepted` 当作已应用或直接重发。

`close_project` 成功表示关闭已被接受，`closing` 表示运行时退场是否仍在进行；IPC 可查询 `get_project_info`，CLI 在关闭完成并释放锁后才执行下一条。

## Conversion 预设

Studio、CLI、IPC 与 AI 使用同一组命令、参数校验和创作入口：

| 命令 | 参数与结果 | 撤销 |
|---|---|---|
| `create_conversion` | 必填 `name`；可选 `folder` 指向 Conversions 桶中已有目录。新预设为 Vorbis 质量 4、Original；返回预设 GUID、名称、路径与配置 | 是 |
| `get_conversion_fields` | `conversion`，返回预设的 GUID、名称、路径和与写入命令同格式的完整规则表 | 只读 |
| `set_conversion_fields` | `conversion` 和完整的 `rules` 数组 | 是 |
| `set_conversion_rule_range` | `conversion` 和从 0 开始的 `rule_index`。可同时给出下界 `min_bytes` 和上界 `max_bytes`，或只移动一个边界。首行下界和末行上界固定 | 是 |
| `set_object_conversion` | `object`、`inherit`，可选 `settings` 指定预设或 `null`，可选 `platform_id` 改写该平台覆写（缺省为 Shared，写入 Shared 引用同时清除各平台覆写）；省略 `settings` 沿用字段组的本地历史，`inherit:true` 不接受 `settings` | 是 |
| `set_default_conversion` | `platform_id` 与 `conversion`：指定该平台的默认预设，`null` 清空 | 是 |
| `get_effective_conversion` | `object`，可选 `platform_id`；返回生效预设、来源对象、平台，以及 Sound 当前语言 Source 的最终采样率 | 只读 |
| `get_conversion_results` | `conversion`，可选 `platform_id`；列出实际引用该预设的各语言有效 Source、原始属性及已有转换产物 | 只读 |
| `convert` | `conversion`，可选 `platform_id`；转换相同范围的 Source，返回 `conversion_result` 计数、错误与 `sources` 结果 | 否 |

对象和预设引用接受 guid 或工程路径；Action 与 Variable 还可写作 `Action:名称`、`Variable:名称`。查询与转换命令的可选 `platform_id` 缺省为当前主平台。预设只保存一份配置；平台差异由对象的 Conversion 字段组平台覆写承担，与其他字段组一致。

`rules` 按源文件字节数匹配第一条包含该大小的规则。每行包含 `max_bytes`、`sample_rate` 和 `format`，Vorbis 行还需要 0–10 的整数 `quality`，PCM 行省略该字段。有限上限严格递增，末行使用 `null`（`Inf`）。采样率可选 `0/8000/11025/16000/22050/24000/32000/44100/48000`；`0` 保留原始采样率，目标不低于原始采样率时也保持原样，不升采样。

`get_item_info` 对可播放定义返回 `conversion` 与 `fieldGroups.shared.conversion`；预设配置位于 `components.conversion`。`get_project_info.default_conversions` 按平台 ID 返回各平台已设置的默认预设 GUID。`get_conversion_results` 不触发编码，尚未生成的 `converted` 为 `null`。`convert` 等待本次转换结束，成功缓存可复用；失败返回 `CONVERSION_FAILED` 并保留逐项错误和已有结果，不使用旧转码作业身份或状态/取消命令。

导出与 Converted 试听共用 PCM／Vorbis 转换缓存。Vorbis 以常驻媒体写入 Pack，支持 1、2、4、6、8 声道。Studio 试听将相同格式的编码块交给开发版 Engine。

## 桌面扩展

| 范围 | 命令及完成语义 |
|---|---|
| 当前选择 | `select_item`、`select_project_item`、`select_bus`、`get_selected_bus`、`select_folder`；总线选择同步完成，查询返回实际选中状态 |
| 画布 | `get_blueprint`、`set_blueprint_layer`、`get_blueprint_layers`、`connect_nodes`、`disconnect_nodes`。画布数据和手势归桌面，内容关系使用共享业务入口。`connect_nodes` / `disconnect_nodes` 以 `output_node_id`、`input_node_id`（对象引用）指定两端，`get_blueprint` 的连线以同名字段给出两端对象。连接和断开 Bus 的 Send 边时，`edge_type` 填 `send`，`send_type` 默认为 `Send`，`duck_target` 默认为 `false`。侧链填 `Sidechain`，开启目标 Ducking 时填 `duck_target: true`。查询结果使用相同的两个 Send 字段。 |
| 布局 | `switch_layout`、`get_current_layout`、`reset_layout`；统一使用 `layout` 参数；命名布局使用 `list_named_layouts` 等命令 |
| 面板几何 | `get_panel_rect` 读取真实可见面板；名称由 `list_panels` 提供，可用 name/typeId/title；多义名称返回 `AMBIGUOUS_PANEL`，隐藏面板返回 `PANEL_NOT_VISIBLE` |
| 控件发现 | `list_ui_windows` 枚举实际顶层窗口，包括独立窗口与对话框；`find_widget` 支持名称、文字、类型、作用域及数量上限，返回总量与截断标志 |
| 控件写入 | `set_widget_value` 校验控件类型、数值范围、可见/启用/只读状态，并返回真实 `state` |
| 事件投递 | `click_widget`、`key_press`、`open_context_menu`、`trigger_menu_action` 返回作业身份；用 `get_ui_operation` 查询执行状态 |
| 对话框 | `answer_dialog` 只接受当前对话框支持的响应；非法响应报错并保持对话框，不默认接受或关闭 |
| 曲线编辑 | `open_curve_editor` 校验真实对象和打开结果，不再无条件报告成功 |

控件命令统一接收以下目标参数：

- `widget_id`：发现接口返回的会话内不透明身份，适用于匿名控件、同名行控件及多实例面板。控件销毁后身份失效，绝不重新匹配同名替代控件。
- `name`：精确匹配唯一 `objectName`。与 `widget_id` 二选一；多义名称返回 `AMBIGUOUS_WIDGET` 和包含身份的 `result.candidates`。
- `scope_widget_id`：可选，将名称查找限定到指定控件及其子控件。可直接使用面板创建响应、`list_panels` 或窗口树返回的身份。

`get_widget_value`、`get_widget_children`、表格/列表/树读取及截图使用相同解析规则。查询可以检查隐藏或禁用控件；交互要求目标可见、启用且不被模态对话框阻塞。`path` 仅供阅读，不是稳定选择器。`get_ui_tree` 未指定目标时默认主窗口；`key_press` 未指定目标时默认当前焦点控件，无焦点时使用主窗口。

`click_widget` 支持可选的成对 `x/y`，坐标相对目标控件；滚动区域控件以 viewport 为坐标系和事件接收者。省略坐标时点击中心，越界坐标在入队前和执行时均拒绝。`double_click` 使用相同位置。`get_tree_data` 的条目返回 `visible`，可见条目另含 viewport 内的裁剪矩形 `rect`，可取矩形中心定位树节点；折叠、离屏或隐藏条目不提供点击矩形。

```json
{"cmd":"find_widget","args":{"name":"sourceActive","visible_only":true}}
{"cmd":"get_widget_value","args":{"widget_id":"<discovered-widget-id>"}}
{"cmd":"click_widget","args":{"widget_id":"<discovered-widget-id>"}}
{"cmd":"get_ui_operation","args":{"operation_id":"<returned-operation-id>"}}
```

队列响应的 `queued: true` 只表示已接受。作业依次处于 `queued`、`running`，最终为 `succeeded` 或 `failed`；失败保留错误原因。投递前再次检查目标存活、界面状态及导出互斥，目标销毁、隐藏或出现模态阻塞均不会被静默跳过。`succeeded` 表示 UI 操作已返回，不表示由该事件触发的业务作业已完成；打开阻塞式对话框的操作可持续为 `running`，直到对话框处理结束。会话保留最近 256 个已完成作业，过期或不存在的身份返回 `UI_OPERATION_NOT_FOUND`。

`open_context_menu` 发送真正的上下文菜单事件，滚动控件使用其 viewport 的坐标；可省略 `x/y` 使用中心，也可同时指定两者。禁止上下文菜单的控件会报错。`trigger_menu_action` 只负责触发菜单项，参数为 `action_text` 和可选统一控件目标；省略目标时使用当前弹出菜单。重复菜单文字或重复表格匹配行会明确报错，不猜测第一项。

`batch` 在任何子命令执行前校验所有子命令名称及参数；不支持嵌套批次。子命令必须是只读命令，或已登记且可撤销的动作。任一子命令失败时撤销本批次已执行的动作，父响应为 `BATCH_FAILED`，并带有失败下标、失败命令、原始错误和已产生的结果。全部成功时作为一个撤销宏提交，响应包含 `results` 与 `revision`。

## 命令迁移

本轮直接统一命名，不保留旧别名。

| 移除的名称 | 当前入口或替代 |
|---|---|
| `init` / `shutdown`（业务命令） | `init_engine` / `shutdown_engine`；CLI 顶层 `init <directory>` 保留 |
| `trigger_action` | `post_action` |
| `import_audio_to_canvas` | `import_audio_files`；删除 `drop_x/drop_y` |
| `set_mixer_volume` | `set_bus_volume_db`；参数 `bus/volume_db` → `bus_name/db` |
| `set_mixer_mute` / `set_mixer_solo` | `set_bus_mute` / `set_bus_solo`；参数 `bus` → `bus_name` |
| `set_output_bus_routing` / `get_output_bus_routing` | `set_output_bus_gain` / `get_output_bus_gain`，仅 Bus；参数 `path/volume_db` → `bus_name/db` |
| `replay_verify` | `compare_files`；`replay_path` → `candidate_path`，样本数与伪音频指标改为字节结果 |
| `get_node_graph` / `set_nodegraph_layer` / `get_nodegraph_layers` | `get_blueprint` / `set_blueprint_layer` / `get_blueprint_layers` |
| `switch_view` / `get_current_view` | `switch_layout` / `get_current_layout`；`view` → `layout`，包括 `reset_layout` |
| `get_exec_errors(clear:true)` | `clear_exec_errors`；查询不再携带清空副作用 |
| `transcode_asset` / `batch_convert_media` / `get_transcode_status` / `cancel_transcode` | 已删除；使用 `convert` 同步生成预设所引用 Source 的缓存，`get_conversion_results` 只读查询 |
| `batch_replace_media(items[].sourceID/new_path)` | 使用 `source_id/path`；无效、溢出及重复身份在替换前拒绝 |
| `set_container_property` 的空间属性、`string_value/object_value` | 标量入口只接受 `volume/pitch` 和 `value`；空间属性使用字段组命令 |
| `set_conversion_settings` | 已删除；使用 `create_conversion`、`set_conversion_fields`、`set_object_conversion` 与 `set_default_conversion`；格式仅支持 `PCM/Vorbis` |
| `key_press(widget)` / `get_ui_tree(root)` | 使用统一的 `name` 或 `widget_id`；可用 `scope_widget_id` 限定作用域 |
| `trigger_menu_action(emit_context)` | 使用 `open_context_menu`；原 `pos_x/pos_y` 改为 `x/y` |
| `trigger_menu_action(button)` | 使用统一控件目标 `name` 或 `widget_id` |
| `batch` | 全部成功后一次撤销；任一步失败则撤销本批次 |
| `open_curve_editor(attenuation/attenuation_guid)` | 使用 `id`（Attenuation 对象引用） |
| `observe` / `unobserve` | 删除未投递观测结果的空接口；需要当前结果时使用 `query_objects` |
| `query` / `search_fulltext` / `search_status` / `run_search_benchmark` / `get_referencing_actions` | 已删除；使用 `query_objects`、`search_objects` 与 `get_references` |
| `ai_event` / `ai_response` | 删除没有接收端的旧注入入口 |
| `apply_template_from_data` | 删除仅完成部分行为的旧入口；创建时使用 `create_project`，成对传入 `template_id` 和 `template_data` |

废弃 Pack 手动管理、旧平台配置、未实现的运行时观测/空间/调制/流式/旧 HarkenLink 等接口不再公开。当前可用能力以运行产物的 `list_commands` 为准；工程平台使用 UUID 命令，空间衰减使用字段组，运行观测使用已实现的性能、Voice 与快照查询。

## Hub 使用的启动接口

以下是 Studio 对 Hub 的稳定接口：只新增，不改含义、不删除。Hub 按 Studio 版本决定使用哪些入口，不读取 Studio 的能力声明；Studio 新增入口时，在下表注明起始版本，并同步 Hub 的版本表。

| 入口 | 起始版本 | 行为 |
|---|---|---|
| `--project <path>` | 所有版本 | 打开工程 |
| `--create-project --project-name <name> --project-location <dir>` | 0.7.0 | 在 `<dir>/<name>/` 新建空工程 |
| `--project-template-id <id>`（随 `--create-project`） | 0.9.4 之后的版本 | 用 Studio 自己的模板库中的模板新建；模板不可用时报错，不创建工程 |
| `--list-templates --json` | 0.9.4 之后的版本 | 不启动界面，标准输出一个 JSON 对象 `{"templates":[{"id","displayName","description"}]}`，只列出能通过 Studio 校验的模板，退出码 0 |
| `--version --json` | 0.9.4 之后的版本 | 不启动界面，标准输出 `{"status":"ok","result":{...}}`；`result` 含 `product`（`HarkenStudio`）、`version`、`buildId`、`channel`，以及供发布脚本核对的 `gitCommit`、`gitDirty`、`editorSchemaVersion`、`packSchemaVersion`、`schemaSnapshotHash`、`schemaArchiveOk`。Hub 只读前四项，用于识别本地构建 |

工程文件 `project.root` 头部的 `studioVersion`（保存时的 Studio 版本）同样是稳定字段，Hub 用它推荐打开工程的版本；更早的工程使用旧名 `savedStudioVersion`。Hub 不读取工程头的其他字段。

已删除的入口：`--self-test`（由 `--version --json` 取代）、`--project-template-file`（改用 `--project-template-id`）。Studio 发布包不再包含 `capabilities.json`。

## 实现与验证

[EditorCommandCatalog.cpp](../../../HarkenStudio/Source/Core/EditorCommandCatalog.cpp) 定义宿主边界与统一描述；[CommandSchemas.cpp](../../../HarkenStudio/Source/Core/CommandSchemas.cpp) 与 [DesktopCommandSchemas.cpp](../../../HarkenStudio/Source/Core/IPC/DesktopCommandSchemas.cpp) 定义参数合同；[CommandArgumentValidator.cpp](../../../HarkenStudio/Source/Core/CommandArgumentValidator.cpp) 递归校验。[IPCServer.cpp](../../../HarkenStudio/Source/Core/IPC/IPCServer.cpp) 统一分派与状态限制。[DesktopWidgetTargets.cpp](../../../HarkenStudio/Source/Core/IPC/DesktopWidgetTargets.cpp) 统一桌面目标身份、交互限制和队列状态。

通用回归覆盖公开目录的完整声明、两宿主合同相等、所有命令拒绝未知参数、嵌套约束与精确身份规则。桌面生命周期回归覆盖重复名称、作用域、失效身份、隐藏/禁用/模态阻塞、入队后目标变化、作业状态及历史容量。CLI 本地流程验证位于 [verify_studio_cli.py](../../../HarkenStudio/Test/E2E/verify_studio_cli.py)。

本轮真实 Windows 桌面会话验证通过：请求外层结构及参数类型拒绝并保留 request_id、完整合同对齐、顶层窗口身份、隐藏控件读取与交互限制、同名候选身份、面板生命周期、队列完成查询、批次参数预检无先行副作用，以及真实未保存确认框阻塞背景交互、取消后原队列操作完成。最终临时报告为 `harken-desktop-contracts-t4kxs3y0/report.json`，仓库本地日志为 `.temp/desktop-contracts-release-smoke.log`。

最终相关原生回归 128/128 通过，结果保存在 `.temp/cli-contracts-release-tests.xml`。其中事务回归覆盖 27 组总线与容器属性的单独/组合修改，验证预览不修改数据、执行确实修改数据，以及回滚完整恢复 Shared 缺省、显式值、平台覆盖和试听状态。总线音高/输出增益及容器音量/音高的事务支持已与实际执行对齐；不会仅恢复当前数值而遗失原有覆盖关系。真实音频与无声设备两套 CLI 流程分别保存在 `.temp/cli-contracts-release-real.log` 和 `.temp/cli-contracts-release-null.log`。

本地验证环境为 Windows。联合构建、禁用 Qt 图形模块的独立 CLI 构建、原生测试和 CLI 流程分别执行；macOS 和其他音频硬件组合尚未验证。
