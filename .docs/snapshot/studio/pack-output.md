# Studio 打包输出

## 构建输入

| 入口 | 工程内容 | 保存与占用 |
|---|---|---|
| Publisher | 当前工程，含未保存编辑 | 构建期间暂停编辑，不自动保存；与 `export_pack` 共用进程内运行管理，来源为 `editor` |
| 会话命令 `export_pack` | 当前会话，含未保存编辑 | 构建期间可按 `run_id` 查询和取消，拒绝修改工程；来源为 `command` |
| Studio CLI 的 `build` | 磁盘上已保存的工程 | 不改写创作文件，仍写产物和缓存。工程已打开、需要恢复或升级时拒绝 |

工程格式为 10，格式 7、8、9 可在 Studio 中升级后打开。当前交付使用 Pack 5 和 PackMetadata 5，格式 4 的包需重新导出并与匹配的运行库一起发布。进程内运行状态为 `running`、`succeeded`、`failed` 或 `canceled`，保留当前运行与最近一次已结束运行，关闭或切换工程时清空历史记录；命令按 `run_id` 取消仅作用于指定的当前运行，桌面取消按钮与关闭窗口会取消当前运行（不区分发起方）。

## 导出范围

| 选择 | 结果 |
|---|---|
| Export Platforms | 决定目标平台，独立于 Publisher 表格的观察平台 |
| Export Checked | 按平台和语言导出勾选包。漏选同语言的 Post Action 依赖时报错 |
| Export All | 导出目标平台全部包，保留原勾选状态 |
| Force Re-export | 默认关闭。开启后重新生成范围内的包，仍可复用已转换媒体 |
| 右键 Export / Force Re-export | 只更新点击的 Action 包及相关清单，按需新建或更新 Init。保留其他 Action 包，仅在限声设置变化时改写其中的限声表，不补导依赖、不清理冗余文件，也不校验新旧包的共享内容是否兼容 |

## 交付文件

Export Directory 默认为工程下的 `BuildPacks/`。相对路径以工程目录为基准。CLI 的 `--output` 和会话的 `output_path` 只覆盖本次包输出目录，波形仍写至工程设置的独立目录。多个输出目录共用波形时，清理可能移除另一目录仍在使用的波形。

| 产物 | 位置 | 内容 |
|---|---|---|
| Init 包 | 各平台目录下的 `Init.bytes` | 必选。保存 Variable 定义（默认允许游戏和 Action 写入）、Label 映射、Layer 和 Bus 上的变量绑定，以及本平台的 Global Max Voice Instances |
| Action 包 | 各平台目录下的 Action `.bytes` | 自带上级 Layer 的设置，以及包内对象的 Ducking。按 ID 引用变量和 Bus，保存包内对象的直接绑定、Match 匹配值、SetVariable 写入值，以及包内每个 Sound 在本平台受到的 Voice Limit。同一包内相同媒体 ID 只存一份 |
| 包伴随文件 | 每个 `.bytes` 同目录、同名 `.json` | PackMetadata 版本与名称映射。Init 提供 Variable 和 Label，Action 包提供 Action 名称与 GUID |
| 外置媒体 | 平台目录的 `Media/<媒体ID>.smf`，本地化媒体增加实际源语言子目录 | 多包可共用同一路径。PCM 和 Vorbis 均支持包内、包外及常驻、流式组合 |
| 工程信息 | 导出根目录的 `Project.json` | 按需输出工程身份、版本、全部平台与语言配置，部分导出也列出完整配置 |
| 波形 | 默认 `BuildPacks/Waveforms/`，文件名为内容哈希加 `.vkd` | 按需输出，包伴随文件记录波形、Sound 和裁剪范围的对应关系 |

## 发布开关

| 选项 | 默认 | 作用 |
|---|---|---|
| Export Project Information | 关 | 开启写出工程信息，关闭后在发布收尾时清除该文件 |
| Export Pack MetaData | 关 | 给本次构建的伴随文件增加包身份、平台、语言、对象清单及适用的外置媒体相对路径。关闭仍保留名称映射 |
| Export Wave Buffer | 关 | 写出波形及索引，生成失败时对应包失败 |
| Auto-clean Redundant Exports | 开 | Export Checked 和 Export All 在全部目标平台成功后按本轮产物清理。右键单包导出不清理 |

## 复用与清理

| 情况 | 处理 |
|---|---|
| 判断是否重建 | 对照生效的平台配置、Action 依赖与祖先属性、源文件内容和转换规则。Init 还受总线、变量、衰减、Layer 上的变量绑定和本次包集合影响 |
| 增删 Action，或增删包内的对象 | 增量导出只重写受影响的 Action 包，与工程规模无关 |
| 修改 Layer 的音量、输出等设置，或在其上增减 Layer | 增量导出只重写其下内容所在的 Action 包 |
| 仅修改 Variable 默认值、写入权限或 Layer、Bus 上的变量绑定 | 增量导出只更新 Init，复用所有 Action 包 |
| 修改 Bus 的音量、效果、发送或 Ducking，新建或删除 Bus | 增量导出只更新 Init，复用所有 Action 包。改用其他 Bus 的对象所在的包随之重写 |
| 修改包内对象引用的变量 ID、Match 匹配值、SetVariable 步骤或直接绑定的曲线 | 增量导出只重写受影响的 Action 包，变量定义有变化时同步更新 Init |
| 仅修改对象的 Voice Limit | 增量导出只重写含有受影响 Sound 的 Action 包。只影响其他平台的覆盖不触发重写 |
| 仅修改 Global Max Voice Instances | 增量导出只更新该平台的 Init |
| 仅重命名 Variable 或 Label | 更新相关名称映射，复用二进制包 |
| 仅修改备注、对象颜色、画布位置 | 不触发包体重建。未引用的资源以及只影响 `Project.json` 的信息也不计入包体变化 |
| 包可复用、外置文件缺失或过期 | 仍会修复对应媒体。包和所有产物均有效时保留原文件，只读产物也可复用 |
| 开启清理的目标平台 | 按本轮清单保留包、伴随文件和媒体。使用 Export Checked 时，取消勾选的包可能被清理，其他包仍在使用的共享媒体保留 |
| 保留范围 | 未选中的现有平台及其引用的波形、Unity `.meta` 和用户文件保留。已移除平台仅清理有记录的旧产物 |

## 工程信息字段

| Project.json | 内容 |
|---|---|
| `projectGuid`、`projectName` | 工程稳定 GUID 与名称 |
| `studioVersion`、`studioSchemaVersion`、`packMetadataVersion` | 导出工具版本、工程格式版本（10）、包元数据版本（5） |
| `platforms` | 各项含 `guid`、`name`、`basePlatform`，不含转换参数。不能据此判断本次导出了哪些平台 |
| `languages` | 全部语言名称，不含 SFX。未配置时为空数组 |

## 包伴随文件字段

| 字段 | 写出条件与含义 |
|---|---|
| `packMetadataVersion` | 必需，与工程信息中的包元数据版本一致 |
| `name`、`guid`、`variables` | Action 名称和 GUID，或 Init 中的 Variable 与 Label 名称映射。与扩展元数据开关无关 |
| `metadata.packStableId` | 开启包元数据时写出。使用十进制字符串保留 64 位精度 |
| `metadata.platform`、`metadata.language` | 开启包元数据时写出平台名、实际构建语言。无语言时为空字符串 |
| `metadata.objects` | 开启包元数据时按 GUID 去重，每项含 `guid`、`name`、`type`、`path`。Bus 只在 Init 中列出。共享依赖的完整定义可能位于别包 |
| `media` | 开启包元数据且引用外置媒体时写出，相对平台目录 |
| `waveforms` | 波形导出成功后写出，以 `soundGuid` 关联波形路径与裁剪范围。路径相对伴随文件，无法相对表示时使用绝对路径 |

## 结果与失败范围

| 情况 | 结果 |
|---|---|
| 单包更新共享资源 | 其他包仍使用的外置媒体保留原路径。同一 Sound 跨包共享时，路由或增益不一致会导致组合激活失败 |
| 空 Action 或全空包组 | 跳过并警告，不生成包。无效依赖仍报错 |
| 只更新单个包，目录中保留的包以已删除的 Bus 为 Ducking 目标 | 导出报错并指出该包，需重新导出它 |
| 只更新单个包，目录中保留的包来自旧版 Studio | 包的格式不同，不能一起加载。导出报错并指出该包，需重新导出全部包 |
| 写盘前输出受阻 | 拿锁后、写盘前统一检查全部待写与待删路径。任一受阻即返回 `OUTPUT_NOT_WRITABLE` 和受阻清单，所有平台均不写入或清理 |
| 源缺失或转换失败 | 相关包及依赖者失败，独立包继续。未引用的缺失源不阻止构建 |
| 平台公共配置或共享路由错误 | 停止该平台，继续后续平台 |
| 警告计数 | 按平台、语言、包分别归属。`warnings` 已含 `global_warnings`，直接相加会重复计数 |
| 部分失败 | 保留已完成包，仍处理工程信息，跳过冗余清理 |
| 取消 | 保留已完成包。收尾前取消跳过工程信息与清理，清理期间取消不恢复已删除文件 |
| 波形目录被占用，无法取得清理锁 | 保留该目录波形并警告，继续其余清理 |
| 输出位置受保护 | 工程根及其祖先、用户设置、音频源和对象目录不可作为导出位置 |
