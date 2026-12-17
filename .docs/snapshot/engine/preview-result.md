# Preview 试听状态码

适用于 Sound、Container、Track、Segment 的试听请求。`0` 表示成功，正数为本次请求的状态。Studio 记录 `engine result` 时会把多个起播错误合并到同一负数。

| 值 | 状态 | 含义 |
|---:|---|---|
| 0 | `VN_PREVIEW_OK` | 起播请求已接受或控制成功 |
| 1 | `VN_PREVIEW_INVALID_ARG` | 参数无效 |
| 2 | `VN_PREVIEW_STRUCT_SIZE_MISMATCH` | 请求结构大小不匹配 |
| 3 | `VN_PREVIEW_NOT_SUPPORTED` | 不支持所需能力 |
| 4 | `VN_PREVIEW_UNKNOWN_HANDLE` | 未知试听实例 |
| 5 | `VN_PREVIEW_STALE_HANDLE` | 试听实例已过期 |
| 6 | `VN_PREVIEW_NO_PROGRAM` | 缺少试听程序 |
| 7 | `VN_PREVIEW_INSTANCE_CAPACITY` | 试听实例容量耗尽 |
| 8 | `VN_PREVIEW_DEVELOPMENT_API_DISABLED` | 开发预览已关闭 |
| 9 | `VN_PREVIEW_PROGRAM_MISMATCH` | 试听程序不匹配 |
| 10 | `VN_PREVIEW_RESULT_CAPACITY` | 结果容量不足 |
| 11 | `VN_PREVIEW_HOST_ERROR` | 宿主或运行时不可用，或发生未分类错误 |
| 12 | `VN_PREVIEW_EFFECT_CAPACITY` | 效果容量耗尽 |
| 13 | `VN_PREVIEW_RESULT_EXPIRED` | 试听结果已过期 |
| 14 | `VN_PREVIEW_UNKNOWN_ID` | 对象未知或媒体不匹配 |
| 15 | `VN_PREVIEW_NO_VOICE` | 没有可用声部 |
| 16 | `VN_PREVIEW_BACKPRESSURE` | 暂时无法接受起播或控制请求 |
| 17 | `VN_PREVIEW_REVISION_CONFLICT` | 起播请求获准前，试听内容已换版 |

## 实例状态与原因

查询已创建的实例时，类型、生命周期和原因分别编号。生命周期值 1 表示准备中，与起播结果 1 的参数错误含义不同。

| 字段 | 值 | 含义 |
|---|---|---|
| 对象类型 | 0 / 1 / 2 / 3 | Sound / Container / Track / Segment |
| 生命周期 | 1 / 2 / 3 | 准备中 / 活跃 / 正在取消 |
| 生命周期 | 4 / 5 | 逻辑播放已完成 / 正在结束可闻声音 |
| 生命周期 | 6 / 7 | 失败后仍有活跃音源 / 失败后仍有可闻声音在结束 |
| 原因 | 0 / 1 / 2 | 无 / 自然结束 / 请求停止 |
| 原因 | 3 / 4 / 5 / 6 | 媒体缺失 / 内容修订变化 / 起播被拒绝 / 超时 |

## 预览装载状态

预览直装报告中的状态描述整份试听内容能否装载，与单个对象的播放请求分开返回。

| 状态 | 装载结果 |
|---|---|
| 0 | 成功 |
| 1 / 2 / 3 | 参数无效 / 读写失败 / 内容过大 |
| 4 / 5 / 6 | 文件标识无效 / 不支持外层格式 / 不支持内容格式 |
| 7 / 8 / 9 | 数据截断 / 长度不符 / 校验失败 |
| 10 / 11 | 解码失败 / 内容语义无效 |
| 12 / 13 / 14 | 能力不可用 / 超出容量 / 暂时无法接收 |
| 15 / 16 | 需重建运行时 / 尚未初始化 |
