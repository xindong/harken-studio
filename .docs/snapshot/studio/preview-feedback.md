# 试听反馈

## 起播提示

| 提示关键词 | 含义 |
|---|---|
| `Waiting for Runtime synchronization` / `Preview queued` | 状态栏显示等待同步，日志记录请求已排队，尚未确认起播 |
| `Playing` / `Play triggered` | 状态栏显示正在播放，日志记录已触发播放 |
| `Container is empty` | 容器为空，Studio 未提交播放 |
| `Action has no playable step` | Action 没有可播放的步骤，未提交播放 |
| `not in the current preview world` | 当前试听内容中没有该对象，提示不带引擎错误码 |
| `Bus topology is still synchronizing` | 总线仍在同步，尚无引擎失败码 |
| `Bus topology failed` | 总线拓扑应用失败，附带原始引擎结果码 |
| `Playback was refused` | 起播被立即拒绝，附带引擎返回值或转换后的试听结果 |
| `Playback failed … after waiting` | 等待同步后起播失败，日志附带结果码 |

## 起播失败码

不同的 Preview 起播状态或同步错误可能对应同一个 `engine result`，仅凭日志数字无法确定原始原因。

| 日志中的 `engine result` | 关联的 Preview 起播状态 | 其他可能原因 |
|---|---|---|
| `-301` | 16，暂时无法接受请求 | 同步等待超时或重试耗尽 |
| `-303` | 11，宿主错误 | 运行时不可用、会话变更或同步失败 |
| `-200` | 其余非零起播状态 | 重新核对时目标已不存在或类型不匹配 |

## 等待与停止

| 阶段 | 限制与结果 |
|---|---|
| 等待工程同步 | 最多等待 5 秒。同步完成后再次核对工程、运行时与目标，超时记为 `-301` |
| 同步后暂时无法起播 | 每 10 毫秒重试，最多 16 次。耗尽同样记为 `-301` |
| 停止试听 | 接受停止请求后仍可能在淡出。实例已失效时结束该次试听，持续无法提交时最多尝试 10 次 |
| `Could not stop` | 停止失败，状态栏提示再次点击 Stop，日志附带结果码 |
