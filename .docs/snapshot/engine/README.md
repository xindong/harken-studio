# Harken Engine

| 查询 | 入口 |
|---|---|
| 播放、变量、混音、输出与监测 | [引擎能力](engine.md) |
| 包内与包外、常驻与流式 | [媒体读取](external-media.md) |
| 引擎返回的负数 | [运行时结果码](vn-result.md) · [负数和无符号值对照](vn-result.md#同一结果的不同显示方式) |
| Preview 起播、控制与实例状态 | [试听状态码](preview-result.md) · [实例状态与原因](preview-result.md#实例状态与原因) |
| 预览内容装载时的正数 | [预览装载状态](preview-result.md#预览装载状态) |
| Studio 试听排队、拒绝或报错 | [日志与结果码的对应关系](studio-logs.md) |

| 场景 | 读哪个值 |
|---|---|
| 运行时操作 | 结果为 0 表示成功，负数定位错误。异步操作还需区分请求已接受和实际完成 |
| Studio 试听 | 先按日志判断失败阶段。Preview 请求状态、实例状态和装载状态是三组独立编号，不能只看数字 |
| 游戏资源 | [Studio 产物](../studio/pack-output.md#交付文件) → [Unity 加载](../integration/integration.md#资源与语言) → [媒体来源](external-media.md#来源与限制) |
