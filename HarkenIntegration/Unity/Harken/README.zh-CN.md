# Harken for Unity

[English](README.md) | **简体中文**

`com.harken.core` 把 Harken 游戏音频引擎集成到 Unity 中。

文档：https://harkenstudio.xd.com/document/0.10.2/zh/unity-%E9%9B%86%E6%88%90.html

## 产品定位

Harken 是一套游戏音频中间件。声音设计师在 Harken Studio 中编排声音与播放逻辑，并导出为 Pack；本包在 Unity 游戏中加载这些 Pack，并通过 Harken 引擎播放，游戏代码按名称触发声音，而不必直接处理音频文件。

## 在 Windows 游戏启动时准备首关声音

如果游戏自行管理音频，可以在 Unity 主线程调用 `await PackBootstrap.StartLevelAsync(source, config, actionNames, cancellation)`。传入平台 Pack 目录创建的 `PackSource` 和首关需要的 Action 名称。支持后台打开设备的 Windows Runtime 会同时准备这些声音。游戏需要立即播放开场声音时，可以在 `onPrepared` 回调中创建发声体、提交 Action，并返回提交结果。该声音会在真实设备上从头播放。返回 `VN_OK` 后设备和首关声音都已就绪。退出关卡时调用 `Preparation.Release()`，结束音频会话时调用 `Session.Shutdown()`。使用默认音频组件的场景仍由组件负责启动和关闭。

## 获取 PlayAction 最终结果

`HarkenAudioSystem.PlayAction` 返回本次提交结果。返回 `VN_OK` 时，请一起保存 `system.PlaybackSessionId` 和返回的 `ActionFiring`，由系统自动释放句柄。在提交前订阅 `system.ActionCompleted`，或在 Unity 主线程调用 `system.TryGetActionResult(sessionId, firing, out var result)`。逐帧更新和下一次 PlayAction 都会触发回收，因此回调可能在下一次提交返回前运行。

`result.Info` 包含 Action ID、最终结果和结束原因。`FirstFailedStep` 按编排顺序记录第一个失败的直接步骤及错误码，后续主动停止也会保留该失败。步骤查询失败时，此字段为空，`StepQueryResult` 记录查询错误。查询和释放操作本身的错误通过 `OperationCompleted` 单独报告。释放重试不会重复通知。

每个组件跨会话保留最近 64 条已观察到的完成记录，`EvictedActionResultCount` 统计被覆盖的条数。请求仍在执行、记录已淘汰或身份不匹配时查询返回 false。关闭会话时尚未观察到结束状态的请求不会生成完成记录。

## 控制播放中的音乐 Action

在 Unity 主线程用 `firing.ControlMusic(VnMusicActionCommand.VN_MUSIC_ACTION_QUERY, out var status)` 查询。将命令改为 `VN_MUSIC_ACTION_PAUSE` 或 `VN_MUSIC_ACTION_RESUME`，即可一起暂停或恢复这次播放的所有音乐根、待执行的交接和淡变。定位用 `firing.ControlMusic(VnMusicActionCommand.VN_MUSIC_ACTION_SEEK, out status, positionFrame)`，位置从音乐起点按 `status.mixRate` 的输出帧数计算。其他命令的位置参数为零。

返回 `VN_OK` 表示命令已受理。继续查询 `status.state` 和 `(VnResult)status.result` 判断执行结果。准备期间 `effectiveMixFrame` 为 `ulong.MaxValue`。定位成功时所有根在同一混音帧切换，失败时保留原播放。位置和代号对应 Action 顺序中的第一个音乐根。独立 Sound 沿用 `firing.Seek` 和原来的定位票据。

## 功能特性

- 在项目设置中选择 Pack 目录即可启动引擎，也可以在代码中以目录、字节或自定义来源启动。
- 按名称投递 Action、停止 Action，并跟踪其播放状态。
- 按名称写入变量，驱动设计好的参数。
- 发声体与听者组件跟随 Unity Transform，实现 3D 空间定位。
- 显式加载和释放 Pack，支持按语言、按平台的 Pack 目录。
- 在 Unity 编辑器中预览 Action。
- 让 Harken Studio 连接正在运行的游戏进行实时观察。

## 环境要求

| 项目 | 要求 |
| --- | --- |
| Unity | 2022.3 及以上 |
| 平台 | Windows x64、macOS、Linux x64、Android arm64-v8a、iOS |
| Unity 内置模块 | Audio、JSONSerialize、UnityWebRequest（已声明为包依赖） |
| 内容 | 由 Harken Studio 导出的 Pack |

## 版本与兼容

- 包版本即 `package.json` 中的 `version` 字段，跟随 Harken Studio 的版本。
- 包内带有两个原生库版本：正式版（`HarkenEngine`）与开发版（`HarkenEngineDev`）。在 **Project Settings > Harken > Project > Native Library** 中选择：*Automatic* 在编辑器与 Development Build 中使用开发版，其余情况使用正式版；*Release* 与 *Development* 在所有情况下固定使用对应版本。修改后需重启 Unity。
- 远程通信只在开发版可用；使用正式版时，相关方法返回 `VN_CAPABILITY_UNAVAILABLE`。
- 原生库的 ABI 主版本与托管绑定不一致时，拒绝启动。
- 每个包版本读取一个 Pack 元数据版本（当前为 5），请使用写出该版本的 Harken Studio 导出 Pack。Pack 二进制版本由引擎自行校验。

## 运行时故障

操作返回 `VN_RUNTIME_RECREATE_REQUIRED` 时，可以通过 `HarkenAudioSystem.RuntimeRecreationRequired` 事件或 `HarkenEngine.QueryRuntimeFault(out RuntimeFaultInfo info)` 查询首次故障。停止提交新操作，关闭当前会话后重新初始化。单次操作返回 `VN_OUT_OF_MEMORY` 时，当前会话仍可继续使用。

## 许可

见 [LICENSE.md](LICENSE.md) 与 [NOTICE.md](NOTICE.md)。
