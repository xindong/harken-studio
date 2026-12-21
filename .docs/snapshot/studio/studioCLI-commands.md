# HarkenStudioCLI 入口速查

Windows 使用 `HarkenStudioCLI.exe`，macOS 使用 `HarkenStudioCLI`。独立运行时提供工程命令，连接 Studio 后还能操作当前窗口和面板。

## 子命令

| 入口 | 用途与输入 |
|---|---|
| `commands` | 列出当前可用命令。可组合 `--search <文本>`、`--category <类别>`、`--read-only` 筛选 |
| `commands <名称>` / `exec <名称> --help` | 查看单条命令的参数、约束与作用范围 |
| `instances` | 列出各版本正在运行的 Studio、工程、实例 ID 与可用状态 |
| `init <目录>` | 创建并保存新工程，以目录名为工程名。目标目录已存在时拒绝 |
| `exec <名称>` | 执行一条命令，参数为 JSON 对象，省略时使用空对象 |
| `run` | 输入由 `cmd` 和 `args` 组成的 JSON 请求数组。先校验全部请求，再在同一会话按序执行，遇错停止；需要原子回滚时在会话中使用 `batch` 命令 |
| `shell` | 保持工程与播放会话。每行输入命令名和可选 JSON 对象，`help` 或 `help <名称>` 查帮助 |
| `list-targets --project <工程.hsp>` | 读取已保存工程的 `project_id`、平台（`id`/`name`/`base_platform`）、语言与 Action（`id`/`name`） |
| `build --project <工程.hsp> --all --platform-id <UUID>` | 对已保存工程导出全部包。重复指定不同的平台 ID 可构建多个平台 |

## 常用调用

示例中的 `GameAudio` 表示工程目录，`<id>` 来自 `instances`，`<UUID>` 来自 `list-targets`。Windows PowerShell 在安装目录下调用时使用 `.\HarkenStudioCLI.exe`。

| 目的 | 调用 |
|---|---|
| 查只读命令 | `HarkenStudioCLI commands --search audio --read-only` |
| 查单条参数 | `HarkenStudioCLI exec set_item_property --help --json` |
| 查询已保存工程 | `HarkenStudioCLI exec list_items --project ./GameAudio --json` |
| 查询与全文搜索 | `HarkenStudioCLI exec search_objects --project ./GameAudio --args '{"text":"Footstep"}' --json` |
| 查询桌面命令 | `HarkenStudioCLI commands --instance <id> --search widget` |
| 批量编辑并保存 | `HarkenStudioCLI run --project ./GameAudio --input workflow.json --save --json` |
| 保留试听会话 | `HarkenStudioCLI shell --project ./GameAudio` |
| 异步提交并自行轮询 | `HarkenStudioCLI shell --project ./GameAudio --no-wait --json` |
| 查询可构建目标 | `HarkenStudioCLI list-targets --project ./GameAudio/GameAudio.hsp --json` |
| 构建指定平台 | `HarkenStudioCLI build --project ./GameAudio/GameAudio.hsp --all --platform-id <UUID> --json` |

## 会话与保存

| 入口 | 编辑与退出 |
|---|---|
| 独立 `exec` / `run` | `--project` 可指定工程文件或目录。`--save` 仅在全部成功后保存，退出时丢弃未保存编辑。已完成的显式保存和导出不会随失败回滚 |
| 独立 `shell` | `save_project` 显式保存。未保存时 `exit` 拒绝退出，`exit --discard` 放弃修改，直接结束输入会报错；打包中结束输入会等打包结束再退出并释放工程锁 |
| `--instance <id>` | 只连接与 CLI 软件版本相同的 Studio。适用于 commands、exec、run、shell，与 `--project` 互斥。断开后 Studio 和修改保留，`--save` 会保存实例中已有的修改 |
| 已连接实例的 `shell` | `exit` 或结束输入仅断开连接。拒绝 `exit --discard`，实例内未保存编辑继续保留 |
| `HarkenStudio --project <路径> --shell` | Studio 自身接收逐行命令，`exit` 同时关闭界面。已有未保存修改时需先保存或明确放弃 |
| `list-targets` / `build` | 工程需已关闭。构建不会保存或升级工程，导出未保存内容使用会话命令 `export_pack` |

## 输入与输出

| 选项 | 行为 |
|---|---|
| `--args` / `--input` | exec 和 run 可使用内联 JSON 或 UTF-8 文件，两种输入互斥。`--input -` 读取标准输入 |
| exec 参数对象 | 例如 `set_preview_context` 接受 `{"media_mode":"Converted"}`，参数对象不含命令名 |
| run 请求数组 | 例如 `[{"cmd":"get_project_info","args":{}},{"cmd":"list_items","args":{}}]`。一次返回各请求的结果，执行时的失败不会撤回前序写入 |
| shell 单行输入 | 例如 `set_preview_context {"media_mode":"Converted"}`。重定向时每行输出一个结果，单条命令失败后会话仍保持打开 |
| `shell --no-wait` | 独立与 `--instance` 会话均适用。收到 `async: true` 后原样返回，不轮询也不因超时取消；工程关闭等待与 `RUNTIME_SYNC_PENDING` 重试不受影响 |
| `--json` / `--verbose` | 前者让标准输出返回紧凑 JSON，含 `protocolVersion` 与 `status`。后者增加标准错误诊断。命令目录与帮助默认输出文本 |
| `--timeout` | 每次异步等待 1–86400 秒，默认 300 秒。仅限 exec、run、shell。已提交的实例操作在超时或中断后仍可能完成 |
| `build` 的 `--output` / `--force` / `--clean-redundant` | 本次覆盖导出目录、强制重建或用 `on`、`off` 控制冗余清理。相对目录以工程目录为基准；输出受阻时返回 `OUTPUT_NOT_WRITABLE` 和 `result.blocked_paths` |

## 退出码

| 退出码 | 0 | 1 | 2 | 124 | 130 |
|---|---|---|---|---|---|
| 含义 | 成功 | 执行失败 | 用法或输入错误 | 等待超时 | 中断 |
