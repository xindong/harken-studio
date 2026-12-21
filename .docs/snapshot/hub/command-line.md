# Hub 命令行

## 图形界面启动参数

| 入口 | 结果 |
|---|---|
| 工程文件路径 | 直接请求打开已有工程 |
| `--show-projects` / `--show-new-project` / `--show-versions` | 打开工程列表、新建工程页或版本页 |
| `--edit-integration` / `--create-integration` | 打开集成管理页 |
| `--harken-project=<工程文件>` / `--unity-project=<工程目录>` | 在集成管理页预选 Harken 工程或 Unity 工程 |
| `--register-local-build=<Studio 可执行文件>` | 登记本地构建，也可用空格分隔路径 |
| `--reveal-local-build` | 配合本地构建登记参数使用，同时打开版本页 |

## CLI 入口

| 平台 | 入口 |
|---|---|
| Windows | `HarkenHubCLI.exe` 或 `HarkenHub.exe --cli` |
| macOS | `HarkenHub --cli` |

直接调用 Hub 主程序时，`--cli` 须为首个参数。CLI 与图形界面共用设置，不打开 Hub 窗口。标准输出为单个 UTF-8 JSON 对象，进度和诊断写入标准错误。

## 命令与确认

无命令、`help` 或 `--help` 返回命令及参数清单。`about` 返回 Hub 版本、构建标识与更新说明。其余命令由命令组和操作组成。

| 命令组 | 无需确认令牌 | 需确认令牌 |
|---|---|---|
| `projects` | `list`、`add`、`select-version`、`open`、`templates`、`create` | `remove` |
| `versions` | `list`、`server`、`download`、`add-local`、`refresh-local`、`verify`、`notes` | `install`、`remove-local`、`repair`、`uninstall` |
| `integrations` | `list`、`add-target`、`locate` | `remove-target`、`link`、`unlink`、`install`、`remove`、`restore` |
| `updates` | `check`、`download`、`status` | `apply` |
| `settings` | `get`、`set` | — |
| `diagnostics` | `paths`、`logs`、`transactions` | `export` |
| `legal` | `show`、`status` | `accept` |

| 命令或参数 | 适用范围 |
|---|---|
| `--build` | `projects select-version` 按构建标识固定版本，传 `auto` 取消固定。`projects open` 仅指定本次使用的构建 |
| `versions notes` | 返回已发布的 Studio 版本及其 Unity 集成包的更新说明地址 |
| `--engine` | `integrations` 中接受该参数的操作仅支持 `unity`，可省略 |
| `--product` | 更新和协议命令使用 `hub` 或 `studio`。`updates status` 同时返回两者的状态 |

## 退出码

| 值 | 结果 |
|---|---|
| 0 / 2 / 3 | 成功 / 参数无效 / 操作失败 |
| 4 | 返回操作计划与确认令牌。核对后以原命令追加 `--confirm <令牌>` 提交，参数或计划变化时需重新核对 |
| 5 | 缺少许可或隐私同意。`legal show` 显示协议，`legal accept` 经确认后记录同意 |
