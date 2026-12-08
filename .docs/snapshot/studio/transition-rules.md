# Transition 规则总览

2026-12-08 整理。Transition 描述 Container 在两次子对象交接时怎么离场、怎么入场，与音乐时钟没有绑定关系：时钟和 Marker 只是端点可能具备的能力。

## 1. 适用范围

| Container 状态 | Transition 表 |
|---|---|
| Random／Sequence + Play Type Queue | 生效，可编辑 |
| Match + Variable Response Live（有匹配轴） | 生效，可编辑 |
| Match + Fixed | 不生效，表数据保留，打包跳过 |
| Random／Sequence + Single、Blend、无匹配轴的 Match | 不挂表 |

每张表至少有一条默认规则 `* → *`，它的端点固定，不能删除。同一组 (Source, Target) 只能出现一次。

原 Queue 的 Splice by Marker 开关已于 2026-12-08 移除：默认规则（Exit Marker + Entry Marker，Tail、Lead-In 开启，无淡变）即为按 Marker 拼接；需要首尾相接时把默认规则改为 Natural End + Initial Position，子对象没有 Marker 时默认规则本身就退化为首尾相接。

## 2. Source + Target：可能出现的端点

### 2.1 端点取值

| 取值 | 含义 |
|---|---|
| `*`（Any） | 任意直接子对象 |
| 具体子对象 | 必须是本 Container 的**直接子对象**；孙对象、父对象、兄弟对象都不能选，写入时拒绝，子对象被移走或删除时相关规则一并清理（可撤销） |

- 候选范围是全部直接子对象，**与 Selection 列表无关**：列表为空、或子对象不在当前模式或当前平台的列表里，也可以为它写规则。
- 端点按子对象身份匹配，不区分同一子对象在列表里的第几次出现。

### 2.2 四种组合与匹配优先级

| 组合 | 优先级 | 例子 |
|---|---|---|
| `A → B` | 最高 | 只管 A 接 B |
| `A → *` | 次之 | A 接任何对象（含 A→A），以及 A 播完无后继 |
| `* → B` | 再次 | 任何对象接 B |
| `* → *` | 默认 | 兜底 |

两条规则都能匹配时，先比 Source 是否指定，再比 Target：`A → *` 优先于 `* → B`。Studio 和引擎的规则一致。表格按这个顺序排列。

### 2.3 特殊交接

| 交接 | 发生场景 | 适用规则 |
|---|---|---|
| A → A | Sequence 列表中同一子对象相邻出现；Random 重复抽中同一项 | **按普通交接匹配**，可以单独写 `A → A`，也可以落到 `A → *`／`* → A`／默认规则 |
| 无 → A | Queue 开始播放；Match Live 从静音行切到 A | 不匹配任何规则（待定，见 §6） |
| A → 无 | Queue 播完无后继；Match Live 从 A 切到静音行 | 只匹配 Target 为 `*` 的规则；Entry、Lead-In、淡入在此没有意义（待定，见 §6） |

Match Live 中变量变化后仍选中同一子对象，不算交接。

### 2.4 端点能提供什么能力

直接子对象只能是 Sound、Segment、Track、Container 四种。每个端点按自身内容算出四项能力：

| 端点类型 | 音乐时钟 | Exit Marker | Entry Marker | 有终点 |
|---|---|---|---|---|
| Segment | Musical 时钟域即有 | 自身有即有 | 自身有即有 | 自身不无限循环即有 |
| Sound | 无 | 无 | 无 | `loopCount ≠ 0` 即有 |
| Track | 无 | 无 | 无 | 自身不无限循环即有 |
| 嵌套 Container | 汇总其直接子对象 | 汇总 | 汇总 | 自身不无限循环且汇总为有 |
| `*` | 汇总本 Container 的直接子对象 | 汇总 | 汇总 | 汇总 |

- **Marker 只属于端点自己的时间轴**，不向外层借用。Sound 即使放在某个 Segment 的 Track 里，也没有 Exit／Entry Marker；Track 里 Clip 引用的 Segment 的 Marker 也不算 Track 的。
- **时钟可以继承**：Source 自身没有时钟时，如果本 Container 位于某个 Musical Segment 之内（先看 placement，再看组织层级），就使用那个 Segment 的时钟。
- **汇总**按三态计算：全部为有 → 有；全部为无 → 无；有有也有无 → 取决于实际播放的子对象。没有子对象的嵌套 Container 视为没有时钟和 Marker、有终点。

Source 只用到时钟、Exit Marker、有终点三项，Target 只用到 Entry Marker。

## 3. Exit + Entry：可以出现的组合

### 3.1 Exit（Source 何时离场）

| Exit | 交接点 | 需要 | 不满足时的退化 |
|---|---|---|---|
| Immediate | 收到交接请求的当下 | 无 | — |
| Natural End | Source 自然播完 | 有终点 | 无限循环时永远不会发生（待定，见 §6） |
| Next Beat | Source 时钟的下一个拍点 | 音乐时钟 | 按 Immediate |
| Next Measure | Source 时钟的下一个小节线 | 音乐时钟 | 按 Immediate |
| Exit Marker | Source 播到自身 Exit Marker | Exit Marker | 按 Natural End → 无限循环时永远不会发生 |

### 3.2 Entry（Target 从哪里进入）

| Entry | 对齐方式 | 需要 | 不满足时的退化 |
|---|---|---|---|
| Initial Position | Target 的 0 点落在交接点 | 无 | — |
| Entry Marker | Target 的 Entry Marker 落在交接点 | Entry Marker | 按 Initial Position |

### 3.3 附加项

| 项 | 作用 | 实际生效条件 | 否则 |
|---|---|---|---|
| Source Tail | Source 在 Exit Marker 之后的内容继续播放 | Exit 为 Exit Marker 且实际生效 | 按 0 秒，显示警告 |
| Target Lead-In | Target 在 Entry Marker 之前的内容提前播放 | Entry 为 Entry Marker 且实际生效 | 按 0 秒，显示警告 |
| Fade（淡出／淡入） | 以交接点为锚点，各自设置起点偏移、时长和曲线 | 任何组合 | 默认关闭，任一侧不是默认值即视为开启 |

### 3.4 5 × 2 组合

| Exit ＼ Entry | Initial Position | Entry Marker |
|---|---|---|
| Immediate | 当下切换，Target 从头开始 | 当下切换，Target 从 Entry Marker 开始；Lead-In 需要排程余量（§5） |
| Natural End | Source 播完后 Target 从头开始，即首尾相接 | Source 播完时 Target 的 Entry Marker 对齐；有 Lead-In 时与 Source 末尾重叠 |
| Next Beat | 下一拍切换，Target 从头开始 | 下一拍对齐 Target 的 Entry Marker；Lead-In 需要排程余量 |
| Next Measure | 下一小节切换，Target 从头开始 | 下一小节对齐 Target 的 Entry Marker；Lead-In 需要排程余量 |
| Exit Marker | Source 的 Exit Marker 处 Target 从头开始；有 Tail 时 Source 尾部与 Target 开头重叠 | Exit Marker 对齐 Entry Marker；Tail 与 Lead-In 可同时生效，形成双向重叠，新建规则和默认规则即为此组合 |

10 种组合全部可选，Tail、Lead-In 两个开关始终可勾选；实际效果按 §3.1–§3.3 的退化链推导。

## 4. 警告规则

每个选项按 §2.4 的能力得到三种状态之一：

| 状态 | 显示 | 说明文字 |
|---|---|---|
| 生效 | 正常 | — |
| 取决于实际子对象 | 警告样式 | 「Depends on the playing／chosen child: …」，说明对应子对象下的退化结果 |
| 不生效 | 警告样式 | 说明退化结果（acts as …／counts as 0 seconds／never happens） |

- 端点引用丢失：Exit 的 Next Beat／Next Measure 按 Immediate，Exit Marker 按 Natural End，Entry Marker 按 Initial Position，均显示「reference is missing」。
- Tail／Lead-In 因 Exit／Entry 选项本身不对而无效时，与因内容缺少 Marker 而无效时，显示的说明文字不同。

## 5. 边界情况

| 情况 | 当前处理 |
|---|---|
| Container 没有子对象 | 只有默认规则，新增按钮禁用 |
| 所有组合（含 A→A、A→*、*→A）都已有规则 | 新增按钮禁用 |
| 只有一个子对象 A | 可写 `A → A`、`A → *`、`* → A` |
| 子对象不在当前列表或平台列表 | 规则照常保留和编辑，运行时不会被匹配到；打包时排除的子对象相关规则跳过 |
| 切换 Container 模式 | 表数据保留，不生效时隐藏，打包跳过 |
| 规则表与平台 | 表各平台共用，不随平台覆盖 |
| Lead-In 或提前开始的淡出遇到 Immediate／Next Beat／Next Measure | 交接点离请求时刻太近时，提前量无处安放，处理方式未定义（待定，见 §6） |

## 6. 待定事项

1. 是否引入「无」端点，统一管理 §2.3 的「无 → A」「A → 无」，以及 `*` 是否也匹配「无」。
2. Natural End 遇到无限循环：维持「永远不会发生」，还是改为「当前这一轮循环结束时离场」。
3. 同一条规则内互相牵制的字段（例如 Exit 不是 Exit Marker 时的 Tail）：维持「可选 + 警告」，还是改为「禁用并保留值」。
4. 排程余量不足时，Lead-In 或提前淡出是推迟交接点（推到下一个拍点、小节线或延后相应时长），还是截断提前量。

## 7. 当前执行链支持

| 内容 | 状态 |
|---|---|
| Exit：Immediate、Natural End | 可打包执行 |
| Exit：Next Beat、Next Measure、Exit Marker | 可编辑，打包时报能力不可用 |
| Entry：Entry Marker | 可打包执行 |
| Entry：Initial Position | 可编辑，打包时报能力不可用 |
| Source Tail、Target Lead-In、淡变偏移 | 只存在于 Studio，打包和引擎尚未使用 |
| 未改动的默认表 | 不进入打包 |
| Queue 子对象 | 打包要求能解析为有限的 Sound 声部 |
| Match Live 子对象 | 打包要求为有限的 Sound、Track 或 Segment |
