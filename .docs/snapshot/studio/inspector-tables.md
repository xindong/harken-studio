# Inspector 字段与表格

## 对象专属字段

| 对象 | 位置 | 内容与操作 |
|---|---|---|
| Sound | Basic → Source | Name、Waveform、Original、Active。按语言分组，组内排序与切换激活音频源。Loop 为播放总次数，可设为 Inf |
| Container | Basic → Selection | Mode、Variable Response、Play Type 与当前平台的 Selections 预览，列表在 Selection Editor 编辑。Queue 另有 Resume From Last 与 Loop |
| Track | Basic → Clip | Clips 按行引用 Child，移动行保留片段时间，起止位置在时间线上编辑 |
| Action | Basic → Step | Type、Target、Delay，展开编辑详情。支持 Play、Stop、Set Variable、Post Action、Reset。Play 的 Probability 为 0–100% 的整数，每次触发独立判定，未命中只跳过该步骤 |
| Attenuation | Basic → Dimension | 按 Property 编辑衰减曲线 |
| Variable | Basic → Status / Label | 类型、范围、默认值与整数索引对应的 Label 名称 |
| Bus | Route → Input / Receive | 只读反查输入和接收来源、音量。Receives 还区分 Send、Sidechain 和 Ducking 状态 |

## 效果与路由

Sound、Container、Layer、Track、Segment、Bus 共用下列编辑入口。

| 位置 | 控制内容 | 边界 |
|---|---|---|
| Basic → Effect | 顺序、Effect、Active | 每链最多 8 槽。新增默认开启，关闭后旁通。整链可按平台覆盖 |
| Basic → Playback → Filter | Low Pass、High Pass、Low Shelf、High Shelf | 整组按平台覆盖，频响预览只显示编写值 |
| Route → Output | 目标 Bus 和输出音量 | 目标共享，音量可按平台覆盖 |
| Route → Send | 混入目标 Bus 的增益 | 行、顺序与目标共享，音量可按平台覆盖 |
| Route → Sidechain | 检测输入增益及 Target Ducking | 音量和 Ducking 可按平台覆盖，开启后驱动目标 Bus 的内建 Ducking |

Send 与 Sidechain 音量范围为 −96 至 +24 dB。同一目标可分别配置 Send、开启和关闭 Ducking 的 Sidechain 各一条。与 Output 同目标时只允许关闭 Ducking 的 Sidechain。任一平台冲突或成环都会拒绝整次编辑。

| 效果来源 | 行为 |
|---|---|
| Custom | 可添加 Limiter。Convert to Shared... 用当前参数创建共享 Effect 并将当前槽切换为引用 |
| Shared | Select Shared Effect... 引用已有 Effect。修改参数会影响所有引用该对象的槽位，参数跨平台共享，Custom 参数按平台作用域编辑。继承的 Custom 只读 |
| 替换与转换 | 保留槽位、顺序和 Active。替换插件使用默认参数，Convert to Custom 复制共享 Effect 的当前参数并解除共享 |
| Effect Editor | 双击打开或复用编辑器，Detach 新开浮窗。未固定的窗口跟随有效的 Effect 对象或单个效果槽选择。改选所属对象或清选时保留当前效果 |
| Pin | 固定当前效果，解除时跟随最近一次有效选择。槽位删除后隐藏参数，撤销可恢复 |
| Limiter | Ceiling 为 −24 至 0 dB，默认 0 dB。Release 为 1 至 1000 ms，默认 100 ms |
| 在播编辑 | 前后都只含 Limiter 的链支持即时增删、重排、替换和参数调整，空链也适用。涉及其他类型时，结构和来源替换延后生效，已安装槽位的 Active 和来源兼容的参数可即时更新 |

### Filter

| 参数 | 范围 | 初始值 |
|---|---|---|
| Frequency | 20–20000 Hz | Low Pass 20000、High Pass 20、Low Shelf 200、High Shelf 6000 Hz |
| Q Value | 0.1–10 | 约 0.7071 |
| Gain | −48 至 +48 dB | 仅两个 Shelf 提供，默认 0 dB |

图上一次拖动可同时修改多个参数，合为一步撤销。频响图不叠加绑定贡献或变量试听值。当前仅支持 Studio 编写、保存与可视预览，尚未接入 Engine CurrentWorld、实时播放或 Pack。

### Voice Limit

位于 Performance，用于 Sound、Container、Layer、Track、Segment，限制同时发声的 Sound 数量，在试听和导出的 Pack 中生效。

| 字段 | 规则 |
|---|---|
| Ignore Parent Limit | 默认关闭，发声同时计入所有上层上限。开启后不计入任何上层。跨平台共享，根对象不显示 |
| Enable Own Limit | 默认关闭，可与上层上限同时生效。关闭时下列三项置灰并保留原值 |
| Max Voice Instances | 1–1000，默认 32 |
| Limit Scope | Per Emitter 或 Global，默认 Global |
| Limit Behavior | Reject New 或 Stop Oldest，默认 Reject New |

工程级上限 Global Max Voice Instances 在 Project Settings → General → Platform Configuration 按平台设置，范围 1–1000，默认 256。

## 继承与平台

| 范围 | 规则 |
|---|---|
| 父级继承 | Sound、Container、Layer、Track、Segment 可继承输出、发送、侧链、空间属性、效果、转换和媒体加载。根对象直接编辑，Bus 不继承效果链 |
| 有效值 | 继承时显示生效值并只读。效果链整体继承，不叠加。关闭继承时恢复本地配置，首次关闭复制有效值。在 Blueprint 中删除子对象自己的 Output，或自己的最后一条 Send、Sidechain，等同于重新开启继承 |
| Rebuild Local | 重新开启继承会保留本地配置。单对象可用当前生效值重建本地配置，替换原本地值 |
| 平台标记 | 单击对比各平台值，继承时显示来源的值。右键 Override on Current Platform 复制当前生效值。已有覆盖时只改当前平台，否则改共享值 |
| 覆盖单位 | Effect 整条链、Filter 全部参数、Enable Own Limit 及其三项设置、当前 Selection 模式整张列表分别整体建立或移除覆盖。Inherit 跨平台共享 |
| Performance → Conversion | Settings 引用 Conversion 对象，可清空。继承时仍能定位和打开该对象 |
| Performance → Media Loading | Stream 与 Separate Media File 默认关闭，共用继承和平台覆盖，分别决定读取方式与存放位置。移除覆盖时两者一起回到共享值 |
| 多选 Conversion / Media Loading | 引用不同 Conversion 时显示混合值，开关分别显示半选。只改一项时各对象保留另一项。全部可继承时可切换继承，全部可编辑时可批改本地值。任一目标失效则整组拒绝，成功合为一步撤销 |
| 多选 Voice Limit | 不同值显示混合，只改一项时各对象保留其他项。Enable Own Limit 混合时其三项不可编辑，选中内容含根对象时 Ignore Parent Limit 不可编辑。任一对象失败则全部不改，成功合为一步撤销 |

## 变量与步骤

| 操作 | 结果 |
|---|---|
| Labels 排序 | 在已有整数索引之间移动 Label 身份与名称，不改变隐藏项 |
| Labels 增改 | 新增填入范围内最低空闲索引。双击序号可改为范围内未占用的整数，名称与身份保留，选择跟随标签。空名称行也占用索引 |
| 曲线 | Step 显示整数、Label 与阶梯，Smooth 显示浮点和连续曲线。切换类型不改写曲线 |
| New Variable | 从绑定按钮或 Binding 表选择 Variables 根或已有目录，名称须全工程唯一。创建与绑定合为一步撤销，取消或绑定失败不留新变量 |
| Set Variable | 每步独立设置 Value 与 Scope，默认 Emitter，也可选 Global。更换目标保留 Scope |
| Post Action | 允许重复引用，拒绝形成直接或间接循环 |
| Reset | 指向 Container，可选 Emitter 或 Global |

### 变量范围变更

最小值须小于最大值，Step 取整后也须满足。若出现不可达的 Match 条件，需确认是否保留。关联变更合为一步撤销，无法保持合法曲线时整体拒绝。

| 选择 | 曲线与写入值 |
|---|---|
| Stretch | 按新旧范围同比缩放曲线横坐标和写入值 |
| Fix | 保留横坐标并裁剪曲线，写入值限制在新范围内。完全越界的 Blend 成员保留为零增益，Binding 扩展区间延续端点值 |
| Cancel | 保持变量、曲线和写入值不变 |
