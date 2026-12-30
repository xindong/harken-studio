# Studio 编辑器表格

## 按任务查表

| 面板 | 表格与用途 |
|---|---|
| Inspector | 编辑对象的源、片段、步骤、衰减、标签、效果与路由，反查 Bus 输入 |
| Selection Editor | Content 编辑容器选择列表，Transition 编辑交接规则 |
| External Editor | Binding 编辑本地变量贡献。Sound Source 的 File Properties 对照原始或已转换音频的属性 |
| Control | Variables 调整试听值与作用域，Variable Bindings 查看绑定与试听曲线 |
| Import Audio Resources | 处理同名文件冲突 |
| Conversion Editor | Configuration 编辑文件大小分段、采样率、格式与质量。Result 对照当前平台的激活源、语言、转换前后大小和比例 |
| Publisher | 选择导出范围，查看平台产物和构建结果 |
| Remote Connect / Monitor | Targets 查找连接目标。Monitor 查看声部、播放对象、总线、效果与事件 |
| Preferences | 快捷键、主题配置与布局预设 |
| Project Settings | 平台和语言按左侧选项切换。平台可配置名称、基础平台与默认 Conversion |

## 行操作

| 场景 | 行为 |
|---|---|
| 表格类型 | 配置表可编辑工程或偏好设置。展示表按查询结果排序，试听值、包勾选等操作只影响各自的使用场景 |
| 刷新 | 保留有效选择，首次打开不自动选首行 |
| 删除 | 优先选择同组下一行，末行选上一行，组空则清选。多选保留存活项 |
| 清选 | 点击表体或表尾空白，或按 Esc。编辑、移动中的 Esc 优先取消操作 |
| 排序 | 可移动行使用拖动柄、右键上下移或 Alt+↑ / ↓。展示表按数据或查询结果排列 |

## Selection Editor

| 模式 | 编辑内容 | 选择规则 |
|---|---|---|
| Random | Child、Weight、Waveform、Repeat | 可重复引用 Child。Single 的 Draw 按权重决定抽取频率，Shuffle 和 Queue 按权重影响顺序 |
| Sequence | Child、Waveform、Repeat | 按列表顺序，支持重复、替换与重排 |
| Match | Child、Waveform、Variable 条件列 | `*` 匹配任意值，列顺序影响优先级，同优先级按行序。Child 为 None 的行照常参与匹配，命中时不播放。缺失 Label 保留原引用 |
| Blend | 每行选择 Variable，编辑 Child 列表与增益曲线 | 横轴为变量值，纵轴为 0–100%。跨行的同一 Child 共用播放，增益相乘，不自动归一化 |

| 播放设置 | 适用范围与取值 |
|---|---|
| Play Type | Random 与 Sequence 为 Single 或 Queue。Blend 为 Simultaneous（全部子项一起开播，变量只改变增益）或 By Region（变量进入子项的曲线区间时从 Entry 开播，离开时停止）。Match 与 Segment 内的 Container 没有此项 |
| Repeat | Random 与 Sequence 的每行一个值，为该行每次被选中时连续播放的次数，从 1 再减为 Inf。重复不计入 Min Repeat Gap 与洗牌顺序。Sequence Queue 中排在 Inf 之后的行标为 Never reached。Segment 内的 Container 不使用 |
| Loop | 在 Inspector 中设置，只有 Sound 与 Queue 具备。Sound 重复整段音频，Queue 重复整个列表 |

| 范围 | 行为 |
|---|---|
| Child | 仅可选当前容器的直属子项。Sound 行显示当前平台和语言的激活源波形，点击波形打开源编辑器 |
| 共享设置 | 模式、Match 变量列、Blend 行的变量与响应设置跨平台共享 |
| 平台覆盖 | 对当前模式整表建立或移除覆盖，包含顺序、重复项、权重、Repeat、条件和曲线。新增 Child 同步加入各平台的 Random 和 Sequence，移除 Child 清理所有模式和平台的引用 |
| 试听与导出 | 按目标平台的当前模式展开列表，Action 或 Track 的直接引用独立生效。未被选中的 Child 不随容器打包 |

### Match 与 Blend

| 项目 | 操作与判断 |
|---|---|
| Match 条件 | `* (Any)` 接受任意值。范围内的整数不超过 64 个时列出全部值，超出时列出 Label 并允许输入范围内整数 |
| Match 引用 | 移动变量时条件整列跟随。缺失 Label 显示 (missing)，不自动变为通配。更换变量时保留原条件，无法解析或越界则拒绝 |
| Match 诊断 | 按 Control 试听值或变量默认值高亮胜出行，None 行同样可以胜出。重复或无法胜出的行提示阻挡行号 |
| Blend 曲线 | 每行每个 Child 只有一条曲线，Smooth 连续，Step 按整数与 Label 显示阶梯。曲线区间外增益为 0%，更换变量保留原坐标 |
| Blend 试听 | 选择 Child 与曲线互相联动，游标取 Control 试听值，Child 提示显示各行增益及相乘结果 |
| 试听跟随 | Random、Sequence、Match 选中行时试听 Child，替换该引用时跟随，清选回到容器。锁定时保持原目标。Inspector 仍编辑容器。Segment 内的 Container 始终试听所属 Segment |

## Conversion Editor

| 字段 | 可选值与操作 |
|---|---|
| Original size range | 从 0 B 到 Inf 连续分段，等于切点时归左段。加号添加切点，双击区间同时编辑与相邻行共用的边界，首尾固定，末行不可删除 |
| Target sample rate | Original 保留原采样率。可选上限为 8000、11025、16000、22050、24000、32000、44100、48000 Hz |
| Target format / quality | 新建 Conversion 默认为不限大小、Original、Vorbis 4。Vorbis 质量取 0–10 的整数，PCM 质量留空 |
| Result | Convert 处理当前平台引用该 Conversion的各语言激活源。可对照源文件、语言、转换前后大小和比例 |

## 工程配置与布局

| 入口 | 保存范围与恢复 |
|---|---|
| Project Settings → Platform | 新工程含 Windows、Android、macOS、iOS。各平台可指定或清空新建根对象的默认转换对象，不回写已有对象 |
| Project Settings → Language | 允许空列表。平台和语言编辑结束时提交，无效输入恢复原值。两者均随工程保存，可撤销 |
| Toolbar | 当前平台、语言与 Original / Converted 选择按工程在本机记忆。语言选择失效时使用首个语言，空列表隐藏语言下拉框 |
| Layout | 切换时保留各布局在当前工程的工作状态。同名保存更新预设，另存后切换至新布局 |
| 重置与删除 | 重置当前或全部布局保留预设，Default 恢复内置状态。删除当前预设后回到 Default 的工作状态 |

## Publisher

| 区域 | 显示与操作 |
|---|---|
| 包树 | Init 必选，General 和各工程语言分别列出 Action 目录与包，不受工具栏语言筛选 |
| 勾选 | 目录批量切换后代。跨平台不一致显示半选，灰显仍可勾选。勾选与目标平台保存在本地，不计入工程撤销 |
| 搜索与展开 | 搜索展开命中项的上级，清空后恢复折叠状态。Ctrl 点击箭头可同时展开或收起全部后代，不影响勾选 |
| 产物 | Built、Size、Modified、File、Version 显示观察平台最近成功的产物，缺失留空 |
| 进度 | 构建窗口显示平台、包和处理阶段。取消按钮、Esc 或关闭窗口均请求取消，任务退出后关闭 |
| 结果 | Result 与 Cost 仅保留在当前工程会话。Cost 统计单包准备和写入耗时，排除共享编译与收尾。下一轮只重置参与行 |
| 导出 | 观察平台和目标平台分别选择。Export Checked 读取勾选，Export All 忽略勾选，右键只针对点击的 Action 包 |
