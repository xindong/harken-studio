# 引擎运行时结果码

直接调用引擎时，0 表示成功，负数表示错误。异步请求返回成功只表示引擎已接受请求，实际执行结果另行报告。

## 成功、参数与内容身份

| 值 | 名称 | 含义 |
|---:|---|---|
| 0 | `VN_OK` | 成功 |
| -100 | `VN_INVALID_ARG` | 参数无效 |
| -101 | `VN_INVALID_CONFIG` | 配置无效 |
| -200 | `VN_UNKNOWN_ID` | 未知对象或句柄 |
| -201 | `VN_STALE_HANDLE` | 句柄已过期 |
| -220 | `VN_CONTENT_NOT_LOADED` | 对象已登记，所属包未激活 |
| -221 | `VN_AUTHORITY_CONFLICT` | 同一会话混用 Pack 和预览直装 |
| -222 | `VN_PACK_STALE_REVISION` | 内容修订与句柄不匹配 |

## 播放、路由与容量

| 值 | 名称 | 含义 |
|---:|---|---|
| -300 | `VN_NO_VOICE` | 声部容量耗尽 |
| -301 | `VN_BACKPRESSURE` | 请求暂未接受，可重试。已受理的 Action 如果某一步以 -301（VN_BACKPRESSURE）失败，该步骤已结束，可能是容量不足或错过执行期限，不能据此重试整个 Action。 |
| -302 | `VN_IN_USE` | 资源被占用 |
| -303 | `VN_NOT_INITIALIZED` | 运行时未初始化 |
| -304 | `VN_ALREADY_INITIALIZED` | 运行时已初始化 |
| -305 | `VN_NO_BUS` | 总线缺失或容量不足 |
| -306 | `VN_NO_VARIABLE` | 变量缺失或容量不足 |
| -307 | `VN_NO_ATTENUATION` | 衰减配置缺失或容量不足 |
| -308 | `VN_NO_PACK` | 包容量耗尽 |
| -309 | `VN_NO_EFFECT` | 效果实例容量耗尽 |
| -310 | `VN_NO_STREAM` | 流容量耗尽 |
| -311 | `VN_NO_ACTION` | Action 容量不足 |
| -312 | `VN_NO_CONTAINER` | 容器或子项容量不足 |
| -313 | `VN_NO_EMITTER` | Emitter 容量耗尽 |
| -314 | `VN_NO_SEND` | 声部或总线的发送槽已满 |
| -315 | `VN_SEND_CYCLE` | 总线发送形成环路 |
| -316 | `VN_EMITTER_ATTACHED` | 声部跟随 Emitter，拒绝单独修改空间参数 |
| -317 | `VN_TRIGGER_CYCLE` | Action 触发关系成环 |
| -318 | `VN_TRACE_TOO_LATE` | 运行状态已改变，无法开始录制 |
| -319 | `VN_UNSUPPORTED_LAYOUT` | 不支持所选声道布局 |
| -320 | `VN_NO_BINDING` | 绑定容量耗尽 |
| -321 | `VN_METER_CYCLE` | 计量控制成环（预留） |
| -322 | `VN_NO_DYNAMIC_ROUTE` | 动态路由缺失或容量不足 |
| -323 | `VN_DYNAMIC_ROUTE_CYCLE` | 动态路由成环 |
| -324 | `VN_DYNAMIC_ROUTE_ORDER` | 动态路由顺序无效 |
| -325 | `VN_REVISION_CONFLICT` | 修订冲突 |
| -326 | `VN_NO_TOPOLOGY_OWNER` | 拓扑所有者不存在 |
| -327 | `VN_CAPABILITY_UNAVAILABLE` | 所需能力不可用 |
| -328 | `VN_RUNTIME_RECREATE_REQUIRED` | 运行时需要重建 |
| -329 | `VN_CURRENT_WORLD_CAPACITY` | 预览内容超出容量 |
| -348 | `VN_OUT_OF_MEMORY` | 内存分配失败 |

## Monitor

| 值 | 名称 | 含义 |
|---:|---|---|
| -330 | `VN_MONITOR_WRONG_THREAD` | 调用线程错误 |
| -331 | `VN_MONITOR_STALE_SESSION` | 会话已过期 |
| -332 | `VN_MONITOR_CONCURRENT_POLL` | 同时轮询同一会话 |
| -333 | `VN_MONITOR_BUFFER_TOO_SMALL` | 缓冲区过小 |
| -334 | `VN_MONITOR_UNSUPPORTED` | 不支持该监测能力 |
| -335 | `VN_MONITOR_PERMISSION_DENIED` | 权限不足 |
| -336 | `VN_MONITOR_STALE_LEASE` | 授权已过期 |
| -337 | `VN_MONITOR_STALE_PLAN` | 采集计划已过期 |
| -338 | `VN_MONITOR_STALE_TAP` | 采集点已过期 |
| -339 | `VN_MONITOR_PLAN_CAPACITY` | 采集计划容量耗尽 |
| -340 | `VN_MONITOR_SESSION_CAPACITY` | 会话容量耗尽 |
| -341 | `VN_MONITOR_PRODUCER_CAPACITY` | 数据生产者容量耗尽 |
| -342 | `VN_MONITOR_STREAM_CAPACITY` | 监测流容量耗尽 |
| -343 | `VN_MONITOR_BUDGET_EXCEEDED` | 超出监测预算 |
| -344 | `VN_MONITOR_INCOMPATIBLE` | 监测协议不兼容 |
| -345 | `VN_MONITOR_SEQUENCE_EXHAUSTED` | 序号耗尽 |
| -347 | `VN_MONITOR_RESYNC_REQUIRED` | 需要重新同步 |

## 设备与文件

| 值 | 名称 | 含义 |
|---:|---|---|
| -400 | `VN_DEVICE_ERROR` | 音频设备错误 |
| -401 | `VN_BAD_PACK` | 包无效 |
| -402 | `VN_BAD_STREAM_FILE` | 媒体不可读、损坏或校验失败 |
| -403 | `VN_BAD_TRACE_FILE` | 录制文件无法创建或写入 |
| -404 | `VN_CURRENT_WORLD_IO_ERROR` | 预览内容读写失败 |
| -405 | `VN_BAD_CURRENT_WORLD` | 预览内容无效 |
| -410 | `VN_PACK_INCOMPATIBLE` | 包与运行时不兼容 |
| -411 | `VN_PACK_PATH_ESCAPE` | 包路径超出允许目录 |
| -412 | `VN_PACK_HASH_MISMATCH` | 包哈希不匹配 |
| -413 | `VN_PACK_CYCLE` | 包依赖成环 |
| -414 | `VN_PACK_CATALOG_CAPACITY` | 包目录容量不足 |
| -415 | `VN_PACK_RESIDENT_CAPACITY` | 常驻容量不足 |
| -416 | `VN_PACK_PROVIDER_FAILED` | 包来源读取失败 |
| -417 | `VN_PACK_INIT_LIFECYCLE` | Init 包当前状态不允许该操作 |

## 游戏接入、变量与远程连接

| 值 | 名称 | 含义 |
|---:|---|---|
| -1000 | `VN_GAMEPLAY_NAME_RETIRED` | 原名称不再指向预期对象 |
| -1001 | `VN_GAMEPLAY_WRONG_PROJECT` | 工程不匹配 |
| -1002 | `VN_GAMEPLAY_CONTRACT_MISMATCH` | 游戏接入约定不匹配 |
| -1200 | `VN_VARIABLE_SCOPE_MISMATCH` | 变量作用域不匹配（预留） |
| -1201 | `VN_VARIABLE_WRITER_FORBIDDEN` | 游戏或 Action 没有写入权限 |
| -1202 | `VN_VARIABLE_EMITTER_SLOT_EXHAUSTED` | Emitter 局部覆盖容量耗尽 |
| -1203 | `VN_VARIABLE_TRANSACTION_EXHAUSTED` | 待处理变量写入已满 |
| -1204 | `VN_VARIABLE_POLICY_INCOMPLETE` | 变量策略与 Init 的条目不一致 |
| -1205 | `VN_VARIABLE_CATALOG_MISMATCH` | 变量目录不匹配 |
| -1206 | `VN_NO_VARIABLE_LABEL` | 找不到变量 Label |
| -1300 | `VN_REMOTE_CLIENT_NO_EVENT` | 没有可读的远程事件 |
| -1301 | `VN_REMOTE_CLIENT_BUFFER_TOO_SMALL` | 远程客户端缓冲区过小 |

## 同一结果的不同显示方式

日志按有符号整数显示。若工具把同一个 32 位结果当作无符号数显示，可按下表对照。

| 日志值 | 无符号十进制 | 十六进制 | 含义 |
|---:|---:|---|---|
| -301 | 4294966995 | `0xFFFFFED3` | 暂时无法接受请求 |
| -200 | 4294967096 | `0xFFFFFF38` | 未知对象或句柄 |
