# 对象树与右键菜单

Explorer 的 Assets 包含 Layers、Busses、Actions、Variables，Shared 包含 Attenuations、Effects、Conversions。两个分区共用对象选区和搜索框，各自折叠、滚动。Resources 同步搜索，使用独立的文件菜单。Hierarchy 在同一棵树中显示全部对象分类。

## 目标与选区

| 触发位置 | 命令目标 |
|---|---|
| 已选行 / 未选行 | 已选行保留整组选区，未选行改为本树单选。右键不切换编辑或试听目标 |
| 分类根 / 空白 | 清除本地对象选区。分类根提供创建位置，空白处只保留禁用的 Operation |
| 键盘菜单 / 快捷键 | 使用当前行与所在面板的对象选区。Explorer 和 Hierarchy 各自保留浏览状态 |
| 混选 | 显示选区内相关候选，整组满足条件才可执行。执行前有目标失效时整组拒绝 |

| 操作 | 面板联动 |
|---|---|
| 选择或双击 | Explorer 选择更新 Blueprint 高亮，双击定位画布并打开编辑器。Hierarchy 双击打开编辑器，保留画布选区和视口 |
| 画布选择 / Locate / Open in Blueprint | 画布选择可联动 Explorer，Hierarchy 保留原选区。Locate 展开目标所在分区并定位，不改变选区，Open in Blueprint 定位画布 |
| 搜索、滚动、展开或关闭菜单 | 保留编辑和试听目标。取消菜单不回退右键确定的本地选区 |
| 新建、复制副本或粘贴 | 仅发起命令的树选中结果。其他树刷新内容并保留有效选区 |

## 创建位置

| 位置 | Create / New Child | 可为该对象新建的父级 |
|---|---|---|
| Layers 根及其 Folder | Folder、Sound、Container、Track、Segment、Layer | — |
| Layer | Sound、Container、Track、Segment、Layer | Layer |
| Sound | — | Container、Track、Layer |
| Container | Sound、Container、Track、Segment | Container、Track、Segment、Layer |
| Track | Sound、Container、Segment | Container、Segment、Layer |
| Segment | Track、Container | Container、Track、Layer |
| Busses 根 | Bus，挂在 Master Bus 下 | — |
| Bus | Bus | Bus |
| Actions、Variables、Attenuations、Effects、Conversions 根及其 Folder | Folder 和对应类型的对象。Variable 可选 Smooth / Step，Effect 可选 Limiter | — |

Folder 用于组织文件。New Child 限单目标，New Parent 要求选中对象同父且可整体移入，根对象或跨父级选择禁用。Container 可选 Random、Sequence、Match、Blend。Random 和 Sequence 默认 Single，也可切换为 Queue。New Parent 建出的 Container 已列入选中的对象，Match 每个对象一行，Blend 用一行包含全部。

Segment 内的 Track 只能以 Container 为新父级，Container 可选 Container 或 Track。在 Segment 内的 Container 下新建或移入 Sound、Segment、Queue 时，外面自动包一层 Track。

## 命令与结果

| 命令 | 条件与结果 |
|---|---|
| New Action | Sound、Container、Track、Segment 可建 Play / Stop，Variable 可建 Set Variable，Action 可建 Trigger Action。每个目标生成一个单步骤 Action |
| Rename | 单目标行内编辑。Action 与 Variable 名称各自在工程内唯一，以英文字母开头，只含英文字母、数字和下划线 |
| Duplicate / Cut / Copy | 纯 Bus 或 Folder 选区隐藏，混入不支持的目标则禁用。副本保留原父级，使用新身份与避重名称。Cut 到粘贴时才移动 |
| Paste | Layers 区对象或 Busses 以外的分类根。单一目标，全部来源均可放入才启用，继承冲突时禁用 |
| Paste Properties | 单个同类型属性源可应用到多个兼容目标，限 Sound、Container、Track、Segment、Layer |
| Delete | 删除及引用清理合为一次撤销，无确认弹窗。选区含 Master Bus 时拒绝整批删除 |
| Open Containing Folder | 单个 Sound，当前平台和语言的所选音源存在 |
| Open in New Tab / Window | 前者逐对象打开 Inspector 标签，后者单选打开浮窗。Folder 不支持 |
| Operation | Expand All / Collapse All 作用于目标子树，分类根覆盖整个分类 |

## 批量操作与命名

| 场景 | 目标与撤销 |
|---|---|
| Cut / Copy / Duplicate / Delete | 按树顺序去重，选中祖先时不重复处理其后代。剪切和复制只更新剪贴板，不写工程撤销 |
| Paste Properties / New Action / Open in New Tab | 去重但保留明确选中的父子。新建后选中全部新 Action，粘贴属性或打开标签保留选区 |
| 批量写入 | Duplicate、Paste、New Action 和有变更的 Paste Properties 各合为一步撤销。New Parent 连同重挂一起撤销。撤销不恢复历史选区 |
| 创建后命名 | 新建对象、Folder、New Parent 和单目标 New Action 预填避重名称。Enter 或失焦提交，Esc 保留默认名。批量新建 Action、复制和粘贴不进入改名 |
| Folder | 创建、改名、移动与删除可撤销，保存时写入磁盘。斜体与星号表示相对上次成功保存仍有改动 |

## 删除后的引用

| 删除目标 | 保留与清理 |
|---|---|
| Variable | 移除关联绑定、曲线及 Match 条件列，Blend 行保留并清空变量 |
| Match 的 Child | 行与条件保留，Child 变为 None，命中时不播放 |
| Transition 规则的 Source / Target | 移除指向该对象的规则，移走子对象时同样处理 |
| Action 的引用目标 | 步骤保留，清空相应目标或时序引用 |
| Effect | 移除引用该对象的槽位，保留 Custom |
| Conversion | 清空对象和平台默认转换中的对应引用 |
| Attenuation | 清空对应衰减引用 |
