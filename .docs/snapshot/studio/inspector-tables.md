# HarkenStudio Inspector 表格现状快照

## 表格清单

| 统计项 | 当前范围 |
|---|---|
| Inspector 主面板 | Sound、Container、Layer、Track、Segment、Bus、Action、Attenuation、Variable、Effect，共 10 类对象 |
| 表格种类 | 10 类，8 类配置表、2 类只读展示表 |
| 对象展示位置 | 25 处，Sound 4、Container 3、Layer 3、Track 4、Segment 3、Bus 5、Action 1、Attenuation 1、Variable 1 |
| 范围外 | Selection Editor、External Editor、Timeline、Grid 等独立编辑面；Effect Editor 的内嵌与独立参数表单不计入表格统计 |

| 对象 | 表格 | Tab > Section | 列名 | 数据与编辑性质 |
|---|---|---|---|---|
| Sound | Sources | Basic > Source | # / Name / Waveform / Original / Active | 音频引用配置 |
| Track | Clips | Basic > Clip | # / Child | 音频片段配置 |
| Action | Steps | Basic > Step | # / Type / Target / Delay / 无标题展开列 | 动作步骤配置，末列展开详情 |
| Attenuation | Dimensions | Basic > Dimension | # / Property / Curve | 衰减维度配置 |
| Variable | Labels | Basic > Label | # / Name | 标签配置，# 显示实际整数索引 |
| Sound、Container、Layer、Track、Segment、Bus | Effects | Basic > Effect | # / Effect / Active | 整链配置与平台覆盖；除 Bus 外沿对象归属层级继承 |
| Sound、Container、Layer、Track、Segment、Bus | Send | Route > Send | # / Target / Volume | 将音频混入目标 Bus |
| Sound、Container、Layer、Track、Segment、Bus | Sidechain | Route > Sidechain | # / Target / Volume / Target Ducking | 将源信号发送至目标检测端，按行启用 Ducking |
| Bus | Inputs | Route > Input | Source / Volume | 输出路由的反向查询，只读 |
| Bus | Receives | Route > Receive | # / Source / Volume / Type / Ducking | Send、Sidechain 的反向查询，只读 |

表注：Volume 以 dB 显示。Container 的选择列表在独立 Selection Editor 中编辑；Inspector 的 Selection 分区依次为 Mode、Play Type（Random／Sequence 时显示）及 Selections 预览窗，显示当前平台、当前模式的列表：Random 为按 Weight 分段的比例条，Sequence 为按顺序等宽排列的带序号步骤格，Match 为按规则顺序等宽排列的“条件 → Child”格，三者各段按分类色填充并写入名称，放不下时截断；Blend 每个 Mixing 行占一行，绘制该行各 Child 的曲线叠加，画法与 Selection Editor 的 Mixing 画布一致（Step 变量只画生效的阶梯，不画画布中用于判断透明度的连续参考线；带渐变填充，曲线范围外不绘制，首尾竖线为实线），颜色按 Child 在该行的顺序取分类色；预览窗单行高与其他预览窗相同，Blend 有多行时按行数增高，行间以 1 像素次要边界分隔；没有内容时留空。单击打开 Selection Editor，平台标记贴在预览窗右侧，代表当前模式的整张列表，单击以标准表格对比各平台的列表（Sequence 与 Match 按列表位置逐行对照，顺序不同即显示差异），右键覆盖或移除当前平台的列表；其后为 Variable Response（Match／Blend 时显示）及对应行为字段；独立表格见[表格快照](tables.md)。

## 公共展示与操作

| 项目 | 当前行为 |
|---|---|
| 字段标题 | 表格上方不重复显示独立字段标签；非表格字段显示表单标签 |
| 列宽与滚动 | 列宽随面板弹性分配，保留用户调整比例；表格按内容展开，由 Inspector 页面滚动 |
| 行选择 | 全部表格可选行，无整行悬停高亮 |
| 配置表排序 | # 列拖动、右键上下移动、Alt+上／下方向键；支持撤销与重做 |
| 排序约束 | Sources 仅同语言组排序且保留 Active；Clips 保留时间位置与片段身份；Labels 在原索引位置间移动身份与名称，隐藏项不变 |
| 只读展示表 | Inputs 无 #；Receives 的 # 仅显示行号；两表均无行移动或增删表尾，视觉列换位不改写路由 |
| 编辑限制 | 只读继承值及其他禁止编辑状态不能修改；平台差异不再显示混合值，始终显示当前平台的值 |

## 专项字段行为

| 表格／字段 | 当前行为 |
|---|---|
| Effects / 模式与增删 | 加号选择 Limiter 插入 Custom，或 Select Preset... 引用已有 Effect；允许跨对象及同链重复引用；减号删除选中行，支持排序与撤销重做 |
| Effects / 容量 | 每条链最多 8 槽；满 8 槽禁用加号，删除到 7 槽后恢复，撤销重做同步状态。新增回调、共享创作校验、CLI 合同和编译检查拒绝超限，不截断数据 |
| Effects / Custom | 普通标签显示插件名称，双击标签按普通停靠及既有布局打开或复用独立 Effect Editor，单击标签不打开；每次单击右侧 detach 按钮均新建独立浮动 Effect Editor，已有同类型实例及原面板保留；新窗沿当前屏幕已有浮窗向右下错开，遇屏幕边缘回绕，已有窗口及已记忆位置不重排；内容左侧的独立 chevron 使用默认箭头指针，Replace 子菜单提供 Limiter 和 Select Preset...，另提供 Save As Preset... |
| Effects / Preset | ObjectRef 保留定位、双击激活和预设选择器；内容左侧的独立 chevron 使用默认箭头指针，提供 Replace > Limiter 和 Convert to Custom |
| Effects / 切换 | 保留行位置、行 GUID、Active；替换插件使用默认参数，Convert to Custom 复制预设当前插件与参数后解除共享，不改预设资产 |
| Effects / 保存预设 | Save As Preset... 使用标准目录／名称选择器，将当前 Custom 配置存为共享 Effect 并切换为引用；创建与切换合为一次撤销 |
| Effects / Active | 新增默认开启，映射旁通配置；Bus 与非 Bus 均接通试听和 Pack，关闭时保留效果实例并旁通 |
| Effects / 在播编辑 | Voice／Bus 编辑前后的链均只含 Limiter（含空链）时，参数、Active、增删、替换和重排即时作用于当前播放，无需停止重播；涉及其他效果类型时，链结构与来源替换延后生效，仅已安装槽位的 Active 和来源兼容的参数可即时更新 |
| Effects / 独立编辑器跟随 | 所有未 Pin 实例只跟随有效的 Effect 预设选择和 FX 行单选；单选只更新已开窗口，不新建。选择 Bus 等所属对象（无论是否有 FX）、其他对象或取消选择均保留当前效果器，不自动选择其他槽位。Pin 保留绑定，解除 Pin 时若最近一次效果器选择仍有效则立即同步，否则保留自身绑定；当前效果器失效时隐藏参数，槽位删除后撤销可恢复，关闭工程清空绑定和选择记录 |
| Effects / 继承 | Sound、Container、Layer、Track、Segment 沿归属父级继承整条链，包括 Custom／Preset、顺序、Active，不与父链叠加；根对象直接编辑自身配置，Bus 不继承 |
| Effects / 本地历史 | 首次关闭 Inherit 复制当前有效链并分配本对象槽位身份；已有本地历史时恢复历史；开启继承保留历史；Rebuild Local from Current Effective Values 使用当前有效链重建本地配置 |
| Effects / 平台 | 整条链是一个平台覆写单元，含槽位、顺序、Custom／Preset、参数与 Active；当前平台已有自己的链时修改只写入该平台的链，否则写入共享链，已有平台链的其它平台保持不变；平台链只能经平台标记右键 Override on Current Platform 建立（复制当前生效的整条链），移除覆写只能整条移除；Inherit 跨平台共享；Bus 同样适用，但没有 Inherit。平台标记贴在 Effects 表格右侧并与表格等高，单击以标准表格对比各平台的链：每行一个槽位、每列一个平台，当前平台标注 (current)，单元格为效果名，旁通时标注 (Off)；各平台的链完全相同时提示无差异 |
| Effects / 有效值 | 继承状态展示当前平台的有效链并禁止增删、排序和修改；继承 Custom 仍可打开编辑器查看，Preset 保留 ObjectRef 导航 |
| Effects / 资产 | Assets 的 Effect 桶通过 New Effect > Limiter 新建；创建后插件类型固定，Inspector 常规属性区仅显示 Notes，无 Status section |
| Effects / 内嵌编辑区 | 双击 Effect 对象在 Inspector 下半区显示 Effect Editor，标题暂用居中的 Details，上半区保留常规属性；初始上下比例 1:1，分隔边框可拖动；每个 Inspector 首次展开后，选择其他 Effect 直接更新内容并保留比例，切换到非 Effect、清空选择、删除当前资产或关闭工程时清空并隐藏，再选择 Effect 自动恢复；每次单击右上 detach 均为当前资产新建独立浮动 Effect Editor，已有同类型实例及内嵌编辑区保留；新窗沿当前屏幕已有浮窗向右下错开，遇屏幕边缘回绕，已有窗口及已记忆位置不重排；固定 Inspector 保持自身对象 |
| Effects / Effect Editor | Limiter 使用两行标准表单：Ceiling 范围 −24～0 dB、默认 0 dB，Release 范围 1～1000 ms、默认 100 ms，提供标准滑条、数值输入与复位；Preset 与 Custom 参数支持编辑、撤销重做及保存，两者均跨平台共享，继承 Custom 只读；独立编辑器支持多实例、固定和布局恢复，槽位编辑器随该槽位的替换、模式切换及当前平台有效配置更新 |
| Effects / 删除资产 | 删除 Effect 移除共享链及未生效本地历史中的对应 Preset 引用行，保留 Custom；撤销一并恢复引用行及其原顺序、Active |
| Send / 新增 | 直接选择目标 Bus，Volume 控制发送到目标混音的增益 |
| Sidechain / 新增 | `Sidechain to...` 新行默认关闭 Target Ducking，`Sidechain to... (Ducking Enabled)` 默认开启 |
| Sidechain / Target Ducking | 开启后，源信号触发目标 Bus 的内建 Ducking。Volume 控制检测输入增益，切换勾选保留当前值。关闭时侧链配置随工程保存，供插件辅助输入使用 |
| 路由 / 目标与增益 | 增益范围为 −96 至 +24 dB。同一来源和目标可各有一条 Send、未勾选的 Sidechain、勾选的 Sidechain。与 Output 同目标时只允许未勾选的 Sidechain，按平台不同的 Target Ducking 也须满足这一点。冲突的选择和切换禁用，任一平台冲突或成环时整次编辑被拒绝 |
| 路由 / 继承与平台 | 继承时行只读，Volume 显示为禁用的滑条与带框数值，与 Target 一致，标记照常附着。Send、Sidechain 是两份独立数据，各有一个跨平台共享的 Inherit。所有平台的混音链路相同：行、行序与 Target 由所有平台共享，没有平台标记，任何平台下修改 Target 都写入共享值，并保留该行的 Volume 和各平台值；只有 Volume 及 Sidechain 的 Target Ducking 可按平台不同。当前平台的单元格已有平台值时修改只写入该平台值，否则写入共享值，已有平台值的其它平台保持不变，与共享相同的平台值予以保留。Bus 改变输出时，只清除与新输出冲突的平台 Target Ducking，Volume 保留。继承的 Ducking 在最终 Sound 上生效，Bus 也可以触发目标 Bus 的 Ducking |
| 路由 / 反查 | Receives 列出当前平台有效路由。Type 为 Send 或 Sidechain，Ducking 在 Send 行留空，在 Sidechain 行显示居中的只读勾选框。可拖动 Type 与 Ducking 之间的分隔线调整列宽。信号图中的发送连线仅标注 Send 或 Sidechain。编辑和撤销作用于所选路由及平台 |
| 平台标记 | 可按平台覆盖的控件右侧贴合 8 个逻辑像素宽的标记；Sources 的 Active 标记在表头右侧，Send、Sidechain 的 Volume、Target Ducking 单元格各带一个标记，Effects 表格右侧带一个整链标记，Container 的 Selections 预览窗右侧带一个当前模式整张列表的标记；Output、Send、Sidechain 的 Target 跨平台共享，不带标记。标记附着在具体参数上，没有行的表格（如空的 Send）不显示单元格标记。标记独立于所附控件，与控件共用边框，不受控件悬停、选中或编辑影响；表头标记不参与列的拖动与调宽。无平台值时使用面板背景色，各处表现一致；可编辑时，仅其他平台有平台值使用 Dock 非焦点标签的强调线颜色，当前平台有平台值使用强调色；只读（含继承）时按所示值的来源判断，任一平台有覆写即以禁用文字色填充，不区分当前平台与其他平台。悬停提示统一为 Platform Mark；仅在可单击或可右键操作时显示悬停反馈，只读且无平台值的标记无悬停反馈。着色时单击列出各平台的值，平台名左对齐、值右对齐，当前平台标注 (current)；继承时列出来源的值。右键菜单为 Override on Current Platform 或 Remove Platform Override，这是建立和移除平台值的唯一入口；参数修改时，当前平台已有平台值则写入该平台值，否则写入共享值，已有平台值的其它平台不受影响。字段组继承时不显示未生效的本地历史。蓝图暂未提供标记 |
| Sources / Language | 关闭时显示普通组，开启时显示全部项目语言组（含空组）；Toolbar 当前语言置顶，其余按项目语言顺序；两类数据分别保留 |
| Sources / 拖入 | 组内导入边框限定目标语言组；Original 引用框独立处理引用替换与高光，拒绝的拖入不转为组内导入 |
| Sources / Active | 同一平台与语言只选一个来源；始终显示当前平台的选择，平台标记在表头右侧，区分语言时在各语言分组右侧 |
| Sources / Name | 音源名称，创建时取源文件名，之后不随文件改名或 Original 更换变化；允许重名，空白或非法输入标红并提示，结束编辑时恢复旧值；改名可撤销，不打断试听 |
| Sources / Waveform | 展示音频裁剪与循环范围，可打开范围编辑；文件缺失时留空且不可编辑 |
| Sources / 缺失引用 | 保留引用及 Active；Original 标红，仅当前平台与语言的 Active 来源缺失使 Sound 标红 |
| Playback / Filter | Sound、Container、Layer、Track、Segment、Bus 的 MixNode 属性；标签加共享预览窗，点击进入 External Editor；全默认时淡化，有非默认值时激活，均可编辑。Filter 整体是一个平台覆写单元，平台标志只在预览窗上；单击标志以标准表格列出各平台之间实际不同的参数（每行一个参数、每列一个平台，当前平台标注 (current)），全部相同时提示无差异 |
| Steps / Set Variable | 详情含 Value 与 Scope；Scope 为 Global／Emitter，默认 Emitter，随步骤保存，更换 Target 不重置 |
| Steps / PostAction | 拒绝直接或间接循环；候选显示循环路径，拒绝不产生修改或撤销记录；重复引用和无环菱形依赖允许 |
| Labels / 索引编辑 | 双击 # 编辑；仅接受当前范围内未占用的整数，空名称行也占用索引 |
| Labels / 提交与取消 | Enter 或失焦提交，Esc 取消；非法输入标红并拒绝提交 |
| Labels / 编辑结果 | 保留标签身份与名称，按索引升序排列，选择跟随标签；支持一次撤销与重做，不自动填空或重编号 |
| Labels / 新增 | 加号补当前范围内最低空闲索引 |
| Labels / 编辑中切换 | 对象、范围、权限或外部数据变化取消草稿；相同数据刷新保留草稿 |
| Variable / Status | Basic > Status 包含 Kind、Range、Default Value 等变量状态字段 |
| Variable 曲线 / Step | 标签、整数刻度与阶梯预览 |
| Variable 曲线 / Smooth | 浮点刻度与连续曲线；切换类型刷新显示但不改写曲线 |

表注：语言分组、导入、缺失恢复与文件操作见[音频源业务结果表](audio-source-lifecycle.md)。

Filter 编辑器上方使用共享曲线画布和刻度，下方沿用 Inspector 的 Low Pass、High Pass、Low Shelf、High Shelf 折叠分节、参数 Slider 和右侧变量绑定插槽。图表与字段共用面板外框，中间 1px 分隔边界可拖动调整高度，悬停只将边界颜色切为主题 accent，拖动命中范围另行扩展。四节依次使用 categorical 0–3 的标题背景、曲线和点。没有 Enable 字段；只有非默认分节显示控制点。大小预览均按工程输出采样率计算频响，横轴固定为 Frequency 的 20–20000 Hz。

Frequency 范围为 20–20000 Hz，四节默认值依次为 20000、20、200、6000 Hz；Q Value 范围为 0.1–10，默认 0.70710678；两个 Shelf 的 Gain 范围为 −48–48 dB，默认 0。预览显示编写值，不跟随 Variable Rehearsal 或叠加绑定贡献。平台覆写以整个 Filter 为单位：当前平台已有覆写时修改任一参数只写入该平台的覆写，否则写入共享值，已有覆写的其它平台保持不变；覆写只能经平台标记右键 Override on Current Platform 建立（复制当前生效的全部参数）；移除覆写也只能整份移除，单独移除某个参数的平台覆写会被拒绝。编辑器内的参数不带平台标志。图上多参数拖动合为一次撤销。当前仅实现 Studio 编写、保存和可视预览；Engine 的 CurrentWorld、实时播放和 Pack Filter 合同尚未接入。

## 新建变量绑定

| 项目 | 当前行为 |
|---|---|
| 入口 | Inspector 绑定按钮与 Binding 表格的 New Variable |
| 位置与名称 | 选择 Variables 根或已有目录；名称预填避重并全选，要求全工程唯一 |
| 目录操作 | 单击只改变创建位置，双击不提交；目录改名或移动保留目标，目录删除后须重新选择 |
| 创建 | Create 确认后同时创建变量与绑定；名称非法或冲突时原地报错 |
| 取消与失败 | 取消、关闭或改绑不创建对象；绑定失败撤回新变量 |
| 撤销 | 创建及绑定合为一次撤销；失败不增加撤销记录 |
| Filter 贡献 | 使用原字段单位和上下限作为纵轴；新建绑定为 0 中性平线，Frequency/Q 的 0 保留在可视轴外；前端不合成或限制原值与贡献之和 |
| Pitch 贡献 | 绑定纵轴统一为 −4800–4800 cent，新建绑定初始为 0 中性平线；保留已有曲线点值，超范围部分位于可视轴外，新编辑限制在 ±4800 |

## 可继承字段

| 范围 | 包含内容 | Inherit 位置 |
|---|---|---|
| 输出 | Target（目标 Bus，跨平台共享）、Volume（输出音量，可按平台不同） | Route > Output |
| 发送 | Sends | Route > Send |
| 侧链 | Sidechains | Route > Sidechain |
| 空间属性 | 声像、3D 开关、衰减引用、衰减距离缩放 | Spatial > Rating |
| 效果器 | 整条 Effects 链，含 Custom／Preset、顺序、Active | Basic > Effect |
| 转换 | Settings（Conversion 预设引用，可清空） | Performance > Conversion，位于 Playback Priority 之后 |
| 媒体加载 | Stream（流式读取）、Separate Media File（独立文件） | Performance > Media Loading，位于 Conversion 之后 |

Conversion 适用于 Sound、Container、Layer、Track、Segment，Bus 与 Action 不适用。该 section 只有 Inherit 与 Settings，与其他字段组一样随 Toolbar 平台编辑 Shared 或平台覆写；根对象隐藏 Inherit，继承时展示有效预设且禁止修改引用，仍保留定位和双击打开独立 Conversion Editor。

Media Loading 同样适用于 Sound、Container、Layer、Track、Segment。两个开关分别决定读取方式和发布位置，默认均关闭。它们共用一个 Inherit，根对象隐藏 Inherit，子对象继承时显示有效值并禁用编辑。平台覆写同时保存两个开关，移除覆写会让两项一起回到共享值。

多选时聚合 Conversion 与 Media Loading，批量修改写入 Toolbar 选定的作用域。不同的 Settings 引用显示混合值，两个布尔字段分别显示勾选、未勾选或半选。只改一个开关时，每个目标保留同组另一项的值。继承状态不同时 Inherit 显示半选。全部目标可继承时可切换 Inherit，全部目标可编辑本地值时可统一修改字段。一次批量修改对应一次撤销和重做，任一目标的快照失效则整组拒绝。单对象可从右键菜单执行 Rebuild Local。
