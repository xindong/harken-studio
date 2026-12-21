# Unity 集成包管理

## 来源与安装位置

| 项目 | 选择规则 |
|---|---|
| Studio 随附包 | 从已安装 Studio 中筛选 Unity 包。优先查找程序旁的 `HarkenIntegration/Unity/Harken`，该目录不存在时查找 `HarkenSDK/Unity/Harken` |
| 外部来源 | 可手选完整包目录或包含 Unity 包的集成目录。未指定来源时可读取 `HARKEN_UNITY_INTEGRATION_PATH`。CLI 安装需要显式指定来源 |
| 包身份 | 按包名 `com.harken.core` 和版本识别。存在多份安装或冲突的 Package Manager 引用时阻止安装 |
| 默认位置 | Unity 工程下的 `Packages/com.harken.core` |
| Assets 位置 | 支持 `Assets/Plugins/Harken`、已有的 `Assets/HarkenSDK` 和自选子目录。排除 Editor、Resources、StreamingAssets、Editor Default Resources、Gizmos 等特殊目录 |

## 操作影响

| 操作 | 前提与结果 |
|---|---|
| 登记或移除 Unity 工程 | 登记目标工程。移除登记前须解除全部关联，工程文件保留 |
| 关联或解除关联 | 只改变 Unity 工程与 Harken 工程的关联，集成包文件不变 |
| 定位 | 重新识别并记录已安装包的位置与版本 |
| 首次安装 | 可新建目录或使用空目录，已有无关文件时拒绝安装 |
| 升级或重装 | 在已识别的包根目录整体替换，即使版本相同也会覆盖本地修改并移除自行添加的文件。更换位置前需先移除原安装 |
| 卸载 | 删除集成包目录及对应的文件夹 `.meta` |
| 恢复 | 替换或卸载失败、中断且仍有有效备份时，可恢复原安装 |

安装、卸载、恢复及其预检都会检查 Unity 工程占用。空闲的残留锁文件不阻止操作，实际占用与无法检查分别报告。

替换或卸载前，Hub 在本机数据目录备份并核验原安装。操作成功后删除备份，不保留用于降级的副本。
