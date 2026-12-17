# Hub 版本与工程管理

## 版本管理

| 操作 | 当前行为 |
|---|---|
| 检查更新 | Hub 与 Studio 的自动检查分别开关。关闭后停止对应的后台检查、重试与下载，仍可手动检查。首次启动未安装 Studio 时也遵循 Studio 开关 |
| 在线下载 | 匿名访问 GitHub Releases 或对象存储，测速选源。来源、哈希、修改时间和大小匹配时续传，重试耗尽后换源重新下载 |
| 安装与修复 | 安装前核对包、版本与构建身份。已登记的相同构建不能重复安装，缺失的安装目录可通过修复重建 |
| 多版本共存 | 区分在线版本、本地包与独立可执行文件。同版本有多个构建时显示目录差异 |
| 失败恢复 | 安装、修复、卸载失败时回滚。重启后可接收未处理的后台任务结果 |
| Hub 自更新 | Windows 通过计划任务、macOS 通过特权服务执行，更新后检查运行状态 |
| Windows 安装 | 按启动用户的显示语言选择简体中文或英文，提权不改变语言。许可协议与隐私政策分别确认。成功页默认勾选以普通用户身份启动，静默自更新不启动 |
| 本地维护 | 登录自启、缓存清理、日志导出、版本验证与卸载 |

## 版本来源与校验

| 来源 | 登记与校验 | 移除或修复 |
|---|---|---|
| 在线版本 | 核对发布清单签名、包大小、哈希和包内文件。手动下载和后台更新各用独立缓存 | Hub 管理安装目录，校验失败可用匹配的包修复 |
| 本地 ZIP | 有配套清单时按签名校验。无清单时按包内文件清单逐项核对 SHA-256，显示“本地包”，不改变在线发布序号 | 可安装、验证、修复或卸载 |
| 独立程序 | 由选中的 Studio 报告版本、构建标识与渠道，显示“独立”。文件变化后需重新检查 | 刷新或移除登记，保留程序文件 |

| 状态 | 对应行为 |
|---|---|
| 安装中 | 后台任务结束后还需确认版本已登记为安装完成 |
| 安装记录损坏 | 拒绝使用不完整记录，不覆盖原件。单独的诊断日志写入失败不改变安装结果 |

## 工程与启动

| 场景 | Hub 行为 |
|---|---|
| 工程库 | 按路径登记并同步 Studio 打开记录，按工程版本推荐 Studio，可固定版本。失效路径置灰，可单条移除或批量清理 |
| 新建工程 | Studio 0.7.0 起支持新建工程。高于 0.9.4 时，Hub CLI 可列出所选 Studio 的模板并按 ID 创建，模板由 Studio 校验 |
| 启动检查 | 正常启动检查清单、主程序和文件尺寸。版本验证、修复与新建工程执行完整性检查 |
| 打开工程 | 启动后由 Studio 处理工程检查、升级确认和错误提示，Hub 不跟踪打开结果 |
| 打开记录 | 接收 Studio 登记的工程路径、使用的构建与打开时间。移除工程登记不删除工程文件 |

## 集成包管理

| Unity 操作 | 条件与结果 |
|---|---|
| 选源 | 按目标引擎筛选已安装 Studio 的随附包，支持手选目录。未指定时可读取 `HARKEN_UNITY_INTEGRATION_PATH` |
| Studio 安装目录 | 优先查找 `HarkenIntegration/Unity/Harken`，不存在时才查找 `HarkenSDK/Unity/Harken`。手选时也可直接选择完整的 Unity 包目录 |
| 识别 | 按包名 `com.harken.core` 和版本识别，检查重复安装及 Package Manager 引用。关联工程和安装文件是两项独立操作 |
| 占用 | 检查、安装、卸载和恢复均检查工程占用。残留的空闲锁文件不阻止操作，无法访问与实际被占用分别报告 |
| 位置 | 默认 `Packages/com.harken.core`，也支持 `Assets/Plugins/Harken`、已有的 `Assets/HarkenSDK` 和自选的 Assets 子目录。排除 Editor、Resources、StreamingAssets 等特殊目录 |
| 安装、升级、重装 | 目标为空目录或已安装的包根目录。替换整个目录，包括自行放入其中的文件。先在 Hub 数据目录完整备份并核验，操作成功即删除备份 |
| 恢复 | 替换或卸载失败、中断且有有效备份时可恢复之前的版本。已成功完成的更新不保留回退副本 |
| 卸载 | 删除安装目录及其文件夹 `.meta`。操作结果按新增、更新、移除、保留分组 |

## 启动入口

| 入口 | 用途 |
|---|---|
| Windows `HarkenHubCLI.exe` 或 `HarkenHub.exe --cli`，macOS `HarkenHub --cli` | 与图形界面共用设置。`help` 查询命令与参数，设置菜单可打开离线指南 |
| `--show-new-project` / `--show-projects` | 打开新建工程页或工程列表 |
| `--edit-integration`、`--harken-project=<工程文件>` | 打开集成管理，指定目标工程 |
| `--register-local-build=<Studio 可执行文件>`、`--reveal-local-build` | 登记、显示本地 Studio 构建 |

## Hub CLI

| 命令组 | 常用操作 | 区别 |
|---|---|---|
| `projects` | list、add、remove、select-version、open、templates、create | select-version 可按构建固定版本，传 auto 恢复自动选择 |
| `versions` | list、server、download、install、verify、repair、uninstall | add-local、refresh-local、remove-local 只管理独立程序登记 |
| `integrations` | list、add-target、remove-target、link、unlink、locate、install、remove、restore | unlink 解除关联，remove 删除集成包目录，remove-target 移除无关联的 Unity 工程登记 |
| `updates` | check、download、apply、status | 目标可选 Hub 或 Studio |
| `settings` / `diagnostics` / `legal` | 设置读写、日志与安装诊断、协议与同意状态 | 与图形界面共用用户设置 |

标准输出为单个 UTF-8 JSON 对象，进度和诊断写到标准错误。

| 退出码 | 结果 |
|---|---|
| 0 / 2 / 3 | 成功 / 参数无效 / 操作失败 |
| 4 | 等待确认，返回操作计划与确认令牌。相同命令通过 `--confirm` 提交，参数或计划变化后需重新核对 |
| 5 | 缺少许可或隐私同意，`legal show` 可查看待确认文本 |
