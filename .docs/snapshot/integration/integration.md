# HarkenIntegration 现状快照

本分册描述 Unity 宿主集成；API 绑定指其中的开发接口与原生投影，不代表完整集成包的职责。

## 能力与边界

| 能力域 | 预期 | 现状 | 状态 |
|---|---|---|---|
| 原语与宿主分层 | Engine 实现原生音频语义，Integration 承担托管互操作与宿主责任 | 原生 ABI 投影与公开包装分层；Unity 管理会话、资源引用、回调和组件生命周期 | 一致 |
| Unity API 可见性 | 游戏使用公开包装，工具实现内部化，Editor 服务独立公开 | 原生声明、ABI 校验、Snapshot / Monitor DTO 和 Bus 结构操作不公开；Voice 参数与 `SetSend/ClearSend` 仍公开，可修改路由；原生 ABI 未裁剪 | 已实现 |
| Action Seek | 已支持的游戏能力有公开 Unity 入口 | `ActionFiring.Seek` 返回 `ActionSeekTicket`；查询区分接受、应用、取消，终态由调用者释放 | 已实现 |
| 同源生成与分类 | 原生签名与远程通道同源，Unity 可见性独立分类 | 生成时检查遗漏或过期分类，托管可见性不改变原生操作及通道策略 | 一致 |
| ABI 保真 | 原生与托管双侧证明布局一致 | 原生编译时与托管运行时均校验布局，提供独立合同验证 | 一致 |
| 零 GC 热路径 | 被测热路径的调用线程托管分配为零 | 通过分配计量及正向分配对照验证；缺原生库时跳过，强制原生验证时视为失败 | 一致 |
| 名称与稳定身份 | 名称和 GUID 均可公开调用，解析基于当前 Pack | Action 名称来自已装载 Action Pack 的伴随 JSON，Variable 与 Label 名称来自 Init。按名查找未知 Action 返回 `VN_UNKNOWN_ID`。带预期名称与稳定 ID 的引用可识别已改名的 Action 并返回 `VN_GAMEPLAY_NAME_RETIRED` | 一致 |
| Action 名称表生命周期 | 名称表与已激活的 Init、项目及 Action 归属一致 | 会话启动时按 Init 建立，Action Pack 装载、刷新与语言切换时更新，会话结束时清除；按名播放要求会话经 `PackBootstrap` 或 `HarkenAudioSystem` 启动 | 一致 |
| AOT | 无运行时代码生成，库名编译时确定 | iOS 使用静态链接，其余平台按构建选择原生库；回调使用静态入口 | 一致 |
| Unity 坐标边界 | 左手转右手、米制，Listener 与 Emitter 转换一致 | 两者共用无状态转换，已有坐标回归验证 | 一致 |
| 托管状态归属 | 状态所有者与释放时机明确 | Unity owner 回收会话、回调、Pack 引用与目录状态；回调内关闭延迟到最外层 Update 返回 | 一致 |
| 平台交付 | 按平台分槽，兼容动态库与 iOS 静态库 | 提供平台产物清单；Android 限 arm64-v8a，包含 Linux x86_64 槽 | 一致 |
| 运行时精简构建 | 嵌入构建剔除工具、编辑器和测试 | 支持仅运行时构建与移动平台交叉编译 | 一致 |
| 客人姿态 | 不夺取宿主的进程级音频会话 | iOS 会负责激活会话，但绝不反激活 | 偏差 |
| Variable 统一写入 | 可选 Emitter 决定 Global / Emitter，结果由 Engine 决定 | `Values.SetValue` 支持 Variable 名称或 GUID，值可为数值、Label 名称或 Label GUID；空间声源的 `SetValue` 写入该声源的局部值；全局写入清除该 Variable 的全部局部覆盖 | 一致 |
| Variable 消费范围 | 局部值归 Emitter，Bus 只读全局 | 同一 Emitter 的不同 Action、Play、Layer 共享局部值；路由不改变范围；无公开旧 setter、batch、SetLabel、Clear / ResetVariables 入口 | 一致 |
| 调用顺序与生命周期 | 不缓存局部值或重排跨 scope 写入 | 同步提交，显式无效 Emitter 拒绝，组件销毁结束 Emitter 及其局部状态 | 一致 |
| 原生库版本 | 发行构建不含开发能力 | 随包提供正式版 `HarkenEngine` 与开发版 `HarkenEngineDev`；项目设置可选自动、正式或开发，自动时编辑器与 Development Build 使用开发版；ABI 主版本不一致时拒绝启动 | 已实现 |
| 容量 | 运行期存储按需增长 | Pack、Action、firing、Emitter 与 Variable 不再有可配置上限；Max Voices 默认 0，按需增长至 16384；旧设置属性标记废弃且无效 | 已实现 |
| Pack 读取形式 | 同一套启动与准备入口覆盖各交付形式 | 桌面目录的普通 `.bytes` 按路径检查与加载，`PackBootstrap` 自动交付相邻的 `Media/`。目录也支持逐包 gzip 和 Windows 常驻 `.hrp`。自定义 reader 与 TextAsset 以整块内存交付 | 已实现 |
| Android APK | 包内资产可按偏移读取 | Pack 与外置 `Media/` 通过同一类回调随机读取 APK 内的未压缩条目。Gradle 后处理将已识别的 Harken 资产路径保存到各模块的 `.harken-uncompressed-assets.txt`，由 Groovy 或 Kotlin 构建脚本加入 `androidResources.noCompress`。APK 使用标准 ZIP 目录，遇到 ZIP64 报错 | 已实现 |
| Pack 元数据 | 每个包版本只读取一个元数据版本 | 当前为 5，其他版本返回 `VN_BAD_PACK`，Pack 二进制版本由引擎校验 | 一致 |
| 语言切换 | 会话内切换且不产生混合状态 | `SetLanguageAsync` 成组替换已装载的 Action，失败不改变任何内容；`SetActionLanguageAsync` 按单个 Action 独立选语言（全局切换后恢复会话语言）；已在播放的声音保持原语言与路由 | 已实现 |
| 首关启动 | 启动与首关准备可并行 | `StartLevelAsync` 启动会话并准备首关 Action；Windows 在装载期间后台打开设备，默认组件启动同样提前打开设备 | 已实现 |
| 故障恢复 | 首次故障可观察，恢复由宿主决定 | `RuntimeRecreationRequired` 与 `QueryRuntimeFault` 提供首次故障；`VN_OUT_OF_MEMORY` 单独出现时会话可继续 | 已实现 |
| 编辑器静音 | Game 视图静音对 Harken 生效 | Mute Audio 以短淡变静音设备输出，混音与计时不受影响；代码可调用 `SetHostOutputMute` | 已实现 |
| 旧接口延续 | 已发布且可用的公开接口改名后，旧名继续可用 | 旧名标 `[Obsolete]` 转发到新接口，不承诺移除版本；固定返回失败的旧清单入口与 `HarkenVariableId` 系列已移除；仓内非友元程序集编译 `Harken.Core` 的旧接口用例 | 已实现 |
| 远程通信可用范围 | 公开方法在两个原生库版本下都可编译 | 正式版返回 `VN_CAPABILITY_UNAVAILABLE`，开发版可用 | 已实现 |
| 示例交付 | 随包不附示例 | 示例与离线文档已移出集成包 | 已实现 |
| 集成安装校验 | 安装位置、身份和所有权可检查 | Hub 以 Unity 包清单识别来源，支持 Packages 与允许的 Assets 子目录；`harken-integration.json` 已移除 | 已实现 |
| 宿主生命周期 | 暂停、恢复、关闭结果可观察，失败可显式重试 | `Suspend/Resume`、`SetSuspended` 与 `RuntimeEnded` 区分阶段结果；Windows 前台默认播放设备切换时自动重开输出并保留会话，关闭参与者异常隔离后继续清理；缺 Content 时保留可恢复会话，provider 异常返回 `VN_PACK_PROVIDER_FAILED` | 已实现 |

表注：零 GC 结论限于被测调用线程热路径，不覆盖资源准备、全部字符串入口或音频线程安全。示例与合同验证不等同于生产接入或移动设备验收。

## 分发与兼容

| 项目 | 当前状态 |
|---|---|
| 产品范围 | 仅维护 Unity Integration，历史 Unreal 集成产品已移除 |
| 产品版本 | Unity Integration 0.10.1 随 Studio 0.10.1 发布，版本以 Unity 包的 `package.json` 为准 |
| 制品名称 | 内部制品为 `harken-integration-bundle`，独立下载为 `HarkenIntegrationBundle` |
| 发布与门禁 | 集成包由 `Integration Artifact` 工作流组装交付，`PR Gate Integration` 执行质量门禁 |
| 发布证据 | 新证据使用 `product=integration`，SBOM 组件名与核验记录产品名一致；既有证据保留原身份，不重写或迁移 |
| Studio 随附布局 | 主目录为 `HarkenIntegration`，同时提供 `HarkenSDK/Unity/Harken` 实体副本供旧 Hub 发现与安装集成包；两份内容逐文件校验一致 |
| Unity 身份 | 外层分发命名不改变 Unity 包标识、程序集、GUID 或工程安装位置 |
| 运行库升级 | 游戏工程需更新集成包才能获得原生运行库修正，单独升级 Studio 不会替换游戏工程运行库 |
| Schema 兼容 | Studio 0.10.1 写出 Pack 5 与 PackMetadata 5（与 0.10.0 一致，0.10.0 导出的 Pack 与绑定可直接沿用）。早于 0.10.0 的工程升级时，用 Studio 0.10.x 重新导出旧 Pack 并与配套集成包一起交付 |
| 发布工具 | 仓内 `HarkenIntegration/Test/PackPublishing` 的 Python 工具调用 StudioCLI 后直接交付导出目录，或生成 Windows 常驻发布物。两种形式均按原路径交付平台 `Media/` 下的文件。Unity 集成包只分发 `Unity/Harken` 下的内容 |

## 命名与兼容边界

Harken 当前没有 SDK 产品。Unity Integration 是引擎集成产品，其托管 API、原生绑定和宿主适配是包内组成部分，不能因提供编程接口就将整个集成包称为 SDK。

| 用途 | 当前命名或保留理由 |
|---|---|
| 当前源码与工具 | 手写托管 API 位于 `Runtime/API`，生成代码位于 `Runtime/Generated`，Unity 适配位于 `Runtime/Unity`；生成符号的可见性与托管投影策略位于 `Binding/binding_policy.json` |
| Hub 当前模型 | 代码成员、方法、类型和 UI 对象使用 Integration；SQL 列 `sdkSourcePath`、`sdkInstallPath` 保持既有拼写，代码正名不触发数据库迁移 |
| 旧版本发现与维护 | 保留 `HarkenSDK` 分发兼容副本、旧环境变量、`Assets/HarkenSDK`、旧备份目录、迁移日志和操作锁名称 |
| 公开接口与数据合同 | 保留公开字段 `sdkCatalogFingerprint`、`sdkSession`，以及既有 JSON 字段、操作步骤 ID 和报告字段；改名会涉及源码或数据消费者，不属于本次产品正名 |
| 指纹 | 保留 `HARKEN-VARIABLE-SDK-CATALOG-V1` 的原始字节，内部标识符使用 API Catalog；改变域字符串会改变既有内容指纹 |
| 工具兼容入口 | 当前参数使用 `--integration-root`、`HarkenIntegrationRoot`，继续接受旧参数与属性；已有资格证据的种类、字段和路径不重写 |
| 测试与第三方 | 原生测试桥导出、测试开关、既有资源键、证据标记和任意输入样本不表示当前产品名称；第三方及平台 SDK 不在治理范围内 |

源码目录移动保留每个 `.meta` 的 GUID、程序集名、命名空间和包标识。Hub 根据已安装清单清理旧的受管文件；用户自行加入的文件仍按所有权规则保留，不因目录含有旧名称而删除。
