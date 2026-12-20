# Unity 兼容性

| 项目 | 当前要求 |
|---|---|
| 集成包 | `com.harken.core` 0.10.1，声明的最低 Unity 版本为 2022.3 |
| 内容格式 | Pack 5、PackMetadata 5。伴随元数据版本不匹配时拒绝加载 |
| 原生库 ABI | 主版本为 2，与绑定不匹配时拒绝启动 |

## 原生插件目标

| 平台 | Unity 插件导入架构 | 库类型 | 可用于编辑器 |
|---|---|---|---|
| Windows | x86_64 | 动态库 `.dll` | 是 |
| Linux | x86_64 | 动态库 `.so` | 是 |
| macOS | AnyCPU | 动态库 `.dylib` | 是 |
| Android | ARM64（arm64-v8a） | 动态库 `.so` | 否 |
| iOS | AnyCPU | 静态库 `.a` | 否 |

## 运行库选择

| 项目设置 | Unity 编辑器 | Development Build | 其他构建 |
|---|---|---|---|
| Automatic | 开发版 | 开发版 | 正式版 |
| Development | 开发版 | 开发版 | 开发版 |
| Release | 正式版 | 正式版 | 正式版 |
