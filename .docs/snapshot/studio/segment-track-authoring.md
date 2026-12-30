# Segment、Track 与 Transition

## 时间与起止

| 项目 | 当前行为 |
|---|---|
| 0 点 | 时间从 Entry 数起，之前为负。小节从 1 开始，Entry 之前从 -1 往回数。没有 Entry 时 0 点在内容开头 |
| 弱起与尾音 | 分别是 Entry 之前和 Exit 之后的内容。没有 Exit 时以内容末尾为界，没有尾音 |
| Segment | 新建为 120 BPM、4/4 拍，Entry 在 0，Exit 在 10 秒。子对象为 Track 与 Container，它们是同一段音乐的声部，共用 Segment 的时间与起止 |
| 独立 Track | 不在 Segment 内的 Track 按秒计时，有自己的 Entry 与 Exit，没有速度与拍号 |
| Exit | 初始跟随内容末尾，手柄为空心。移动后固定，手柄变为实心，右键 Follow Content 恢复跟随 |
| 速度与拍号 | 每个 Segment 各有自己的值，在时间线左上角设置，不继承，各平台相同。Tempo 为 1–999，拍号分子不超过 32，分母为不超过 32 的 2 的幂 |
| Time Base | 决定改变速度时什么留在原处。Absolute（默认）保留片段起点与标记的时间，Musical 保留它们所在的拍。片段长度始终不变，改变 Time Base 或拍号不移动内容 |

## 时间线

| 对象或操作 | 当前行为 |
|---|---|
| 时间尺 | 默认 Seconds with Bars-Beats，可改为 Seconds、Bars-Beats 或 Bars-Beats with Seconds。双行时下行为主刻度，网格与吸附跟随主刻度。音乐网格每四分音符 960 tick，最细至十六分音符（240 tick）。独立 Track 只有 Seconds |
| 声部 | 每条 Track 占一行。Container 把自己的声部收在同一行，可逐层嵌套，各声部的名称下写明播放条件，没有列表行指向时为 Not used |
| 加入声部 | 左上角加号和右键菜单可新建 Track 或指定模式的 Container。对象可从对象树拖到空白处或 Container 的名称格，放下前预览新增的行 |
| 顺序与行高 | 左侧把手只在同一层内换位。拖行的下边缘改高度，拖 Container 的下边缘时其中各行按比例变化，双击恢复默认。独立 Track 随窗口高度调整 |
| Clip | 从对象树拖到 Track 上时在落点放置，来自别处的对象一并移入该 Track。起点对应子对象的 Entry，子对象的弱起不在片段中播放。支持改长度、多选、拖动和跨轨移动，起点可早于 Entry。重叠片段同时播放 |
| 音频文件 | 拖到 Track 上时在落点放置片段，拖到 Container 的名称格时每个文件新建一条 Track。空白处不接受 |
| 拖动 | 默认吸附网格、可见片段的边缘和标记，按住 Alt 暂停吸附，Esc 取消本次操作 |

## 定位与选择

| 操作 | 结果 |
|---|---|
| 移动标记 | 拖动手柄或竖线，松手后提交一步撤销。双击或右键 Enter Value 精确输入，单位随 Time Base 为秒或拍。移动 Entry 时内容留在原处，移动的是 0 点。Entry 不晚于 Exit |
| 移动游标 | 点击或拖动标尺，双击手柄或右键 Enter Value 精确输入，Home / End 移到内容首尾。打开时间线时停在内容最前面 |
| 重叠时的命中顺序 | 标记优先于游标，游标优先于片段。片段右边缘与标记重叠时改片段长度 |
| 选中轨道 | 单击轨道头、轨道的空白处或其中的片段，或用 Tab 移到轨道头。选中 Container 时其中的声部一起高亮，单击轨道下方的空白处取消。同样只限时间线内 |
| 单击片段 | 仅改变时间线选区，不切换全局对象或试听目标。Ctrl 切换单项，Shift 选择范围 |
| 双击片段 | 子对象是 Segment 时进入它的时间线，试听目标随之切换。其他对象在 Inspector 中显示 |
| 框选 | 普通框选替换选区，Ctrl 反选命中项，Alt 从原选区减去命中项 |
| 片段重叠 | 起点较晚的在上，同起点按存储顺序后者在上。优先命中上层片段，拖动预览置顶 |
| 滚轮 | 以指针为中心缩放时间，Shift 横向滚动，Ctrl 缩放全部轨高。左侧轨道区滚动轨道列表。双击标尺显示全部内容 |

## 试听位置

| 场景 | 结果 |
|---|---|
| 点击 Play | 可见的时间线正显示试听对象时，从它的游标处开始，弱起与尾音内均可。游标在内容最前面或内容之后时从头播放 |
| 播放期间 | 时间线显示播放位置。点击标尺或松开游标时跳到该处，拖动途中不跳，落在内容之后时不跳 |
| 播放 Container 或 Action | 时间线不显示播放位置 |

## 移动与归属

同一 Segment 内可整体移动多选片段，保留片段 GUID 和相对轨道偏移。片段、对象树归属和文件夹位置一起撤销。

| 移动范围 | 对象与音频 |
|---|---|
| 同一对象的全部片段移到目标轨 | 迁移原对象，保留对象身份和片段引用 |
| 同一对象的部分片段移到目标轨 | 为移走的片段建立独立对象，仍共用原音频资源。其余片段和原对象留在原轨 |

对象进出 Segment 时自动换算。拖放、粘贴、New Parent 和命令的结果相同，换算并入同一步撤销。

| 进出 Segment | 结果 |
|---|---|
| Queue 移入 | 外面包一层 Track，内部不变 |
| 其他 Container 移入 | 成为声部。其中的 Sound、Segment 与 Queue 逐级各包一层 Track，列表行和规则端点改指新的 Track |
| Track 移入 | 使用 Segment 的 Entry 与 Exit。Segment 原本没有 Track 时，改用移入 Track 的 |
| 移出 | 包上的 Track 保留，每条 Track 带走所属 Segment 的 Entry 与 Exit |
| 片段位置 | 相对 Entry 不变。两边的 Time Base 都是 Musical 时保留拍位置，其余保留时间 |

## Transition

Queue 与响应为 Live 的 Match 在 Selection Editor 中编辑交接规则，Match 没有条件列时同样显示。其他模式不显示，已写的规则保留。

| 规则项 | 可选 | 默认与限制 |
|---|---|---|
| Source / Target | 直属子对象、None、`* (Any)` | 每组端点一条规则，先比较 Source 再比较 Target，写得更具体的优先。`* → *` 始终存在，None → None 不可用。子对象删除或移走时，指向它的规则一并移除 |
| Exit At | Immediate、Next Beat、Next Bar、Exit Point | 默认 Exit Point，Segment 内默认 Next Beat。Queue 固定为 Exit Point。Segment 外 Source 为 None 时固定为 Immediate，对 Queue 同样如此 |
| Enter At | Entry Point、Same Position | 默认 Entry Point。Segment 内固定为 Same Position。Queue 固定为 Entry Point，Segment 外 Source 为 None 时也是 |
| Post-Exit / Pre-Entry | 开、关 | 默认开。分别决定 Source 的尾音和 Target 的弱起能否发声 |
| Fade | 淡出与淡入各自的起点、时长和曲线 | 默认关闭，起点以交接点为准。单击打开淡变编辑器，拖动两端手柄和曲线，吸附到交接点、标记和另一条淡变 |
| When Late | Postpone、Stay on Time | 默认 Postpone，变化来得太晚时推迟交接点，弱起与淡入完整放完。Stay on Time 保持交接点，弱起只放剩余部分，淡入加快走完。Exit At 为 Immediate 时不可用 |

| 情况 | 显示与取值 |
|---|---|
| 固定的字段 | 显示生效值并禁用。已存的值保留，切换模式或移动后恢复 |
| 用不上的字段 | 单元格留空，悬停说明原因，例如 Source 为 None 时的淡出与 Post-Exit |
| 没有设置过的 Exit At | 按所在位置取默认值，移动后随之改变，选定后固定 |
| 播放时做不到的选项 | 没有节拍可等、没有 Exit 或已经越过时按 Immediate，对应位置已到 Target 的 Exit 时按 Entry Point。规则本身不改写 |
