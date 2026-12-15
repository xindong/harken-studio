# Studio 主题配色、排版与尺寸

2026-12-01 内置主题改名为 Harken。2026-11-26 核对了 Preferences 中的配色、排版与尺寸设置。主题参数与界面缩放的核对日期为 2026-11-07，默认字体与尺寸为 2026-11-06。2026-11-28 更新了默认主题的悬停和选中职责。2026-11-30 拆分 Main shell header / Dock header / Main shell footer 三项底色，Colors 改为分类分组表格，色块改为可单击编辑的字段，Spacing & Sizing 增加分类与搜索过滤；同日激活色与标记色改名为激活（`state.activated`）与标记（`state.marked`），新增组件高亮 `component.highlight` 与独立的滑杆底轨 `component.sliderTrack`，普通页签与设置侧栏的当前项不再使用强调文字，参数滑块改为从零点填充并以颜色区分是否改动过；禁用改为叠加半透明的 `state.disabledOverlay`，取代固定的禁用前景 `text.disabled`。2026-11-29 新增播放与滚动条滑块职责，全局职责统一归入 Globals 前缀的六个分类并改用语义键名，新增停止职责，选中底色加深，下拉选项与普通列表的选中样式统一，对象树只为当前试听对象使用强调色，Tools 分类移至全局分类之后。

主题拥有自己的颜色职责、职责到绘制位置的绑定和一个或多个色卡。色卡提供该主题各职责的颜色值及明暗模式，用户修改按主题和色卡隔离。不同主题可以使用不同的职责清单；一个主题可以让网格复用边界色，另一个主题可以提供独立网格色。Renderer 继续消费完整、不可变的样式快照。

内置主题命名为 **Harken**（`harken.studio.default`，2026-12-01 前名为 Studio Default，主题 ID 不变），提供 **Dark**（`dark`，默认）和 **Light**（`light`）两张色卡。Dark 保留原有深色视觉；Light 提供适合浅色表面的文字、交互、边界和领域绘图配色。之前用于测试的 Amber 已移除。项目对象标记色仍属于项目数据。

## Harken 字体职责

默认排版只区分四种职责，不为面板、控件类型或绘图领域另设字号层级。Dark 与 Light 共用这套规范。

**Preferences → Appearance → Theme Configuration → Typography** 以 Body、Title、Caption 和 Monospace 各占一行。`Role` 显示职责名称，悬停可查看用途。`Family` 显示当前字族，菜单直接列出主题提供的字体，也可选择 `Use Font in Current System...` 打开本机字体列表。输入部分字族名即可筛选，选中后点击 `OK` 应用到当前职责。即使两个来源有同名字族，也可按来源分别选用。`Size` 以 pt 表示字号，`Weight` 设置字重。选中职责行后，`Reset Selected` 一起恢复该职责的字族、字号和字重。`Reset All` 恢复四个职责。修改按主题和职责保存在 `Appearance/ThemeFonts`，同一主题的所有色卡共用。

| 职责 | 默认字号 | 使用边界 |
|---|---|---|
| `Body` 正文 | 10pt | 字段名与字段值、菜单、按钮、表格、Dock 标签、蓝图正文、普通数值输入 |
| `Caption` 辅助文字 | 9pt | 坐标刻度、元数据、副标题、提示文字和紧凑状态信息 |
| `Title` 页面或内容标题 | 12pt | 页面标题与 Assistant 内容标题；不用于普通分组条目 |
| `Mono` 等宽技术文本 | 跟随正文，默认 10pt | 代码、命令和需要字符对齐的原始日志；音量、时间、频率等界面数值使用正文体 |

Harken 的比例字体优先采用系统已安装的 Inter，其次是 Segoe UI，两者都不可用时使用 Qt 的默认无衬线字体。等宽字体在 Windows 上优先使用 Consolas，在其他平台使用 Qt 的系统等宽字体（`FixedFont`）。缺少中文字形时由 Qt 补齐。默认字宽为 100%，不追加字距或词距。字重只使用常规 400 与强调 600。分节、分组和蓝图对象标题采用正文尺寸加强调；字段名、字段值和普通列头采用常规字重。已有的修改态斜体等状态语义继续保留。

`ThemeTypography` 是默认值的唯一来源，`FontManager` 统一解析字体并生成供 QSS 使用的字体声明。控件和 Painter 选择相同的职责，禁止另写像素字号、任意字重或独立字体候选列表。空的比例字体族继承正文；辅助与等宽文字的默认字重继承正文，等宽字号也继承正文。强调字重共用标题字重，不再增加一个强调字号层级。工具提示和 Assistant 富文本也使用此入口。蓝图副标题的占用高度由实际字体指标计算。

面板字号设置的 `0` 表示跟随主题，不再保存七组不同的面板默认字号。加载旧设置时，旧版默认值归零，非默认值保留；Assistant 的旧像素字号转换为 pt。新值保存为 `PanelFontSizePt_*`，优先于旧的 `PanelFontSize_*`。这一迁移无法区分“用户显式选择了恰好等于旧默认的值”和“从未修改默认值”，两者都会跟随主题。

主题包仍使用版本 7，字体职责只接受 `title`、`body`、`caption`、`mono`。旧的 `heading`、`label`、`axis` 别名，以及 Curve readout、Waveform 标签等领域字号键已于 2026-11-07 移除，出现时按未知键拒绝加载。QSS 中字体统一由职责字体声明提供，不再在同一规则里重复声明常规字重或字距；单独的字重声明只能取主题的常规或强调字重。业务侧暂不提供百分比字号接口，出现真实的字号梯度需求时再引入“职责 + 档位偏移 + 主题比例”的方式。

主题作者在 `tokens` 的 `fonts.<role>` 中选择该职责的默认字族。只设置 `pointSize` 或 `weight` 时，字族来源和候选名单一起继承。子主题重新指定来源时，新声明替换整组候选。Title 和 Caption 在继承链中都没有自己的字族声明时跟随 Body。

| 字族来源 | `fonts.<role>` 示例 | 解析规则 |
|---|---|---|
| 主题提供 | `{"source":"theme","family":"Example Sans"}` | 必须指定一个字族名，按字体文件内部的名称匹配当前主题或继承的字体资产。找不到该字族时，主题加载失败。 |
| 系统默认 | `{"source":"systemDefault"}` | 省略 `family`。正文、标题和辅助文字使用 Qt 的系统界面字体（`GeneralFont`），等宽文字使用系统等宽字体（`FixedFont`）。 |
| 指定系统字族 | `{"source":"system","family":["Inter","Segoe UI"]}` | `family` 接受一个字族名或非空的有序名单，选用本机第一个已安装的候选。候选均不可用时，比例文字采用 Qt 默认无衬线字体，等宽文字采用 Qt 系统等宽字体。 |

现有 v7 主题的单个字族名（如 `{"family":"Inter"}`）沿用指定系统字族的语义。仅在资产映射中登记 TTF 或 OTF 会将包内字体列在 `Family` 菜单中，默认字族由上表中的声明或继承决定。每个字体文件上限为 32 MiB，主题内生效的字体文件合计上限为 128 MiB，同一路径只计算一次。

应用主题时，先发布正文默认字体供原生样式表解析继承值，再更新样式表和调色板，随后重新发布正文默认字体，清除 Qt 安装样式时重新载入的控件类别字体，最后设置辅助文字提示字体并通知显式字体消费者。主题应用入口负责菜单、菜单栏和普通控件的默认字体约束，控件显式选择的字体职责和用户字号继续生效。首次创建、已有控件和连续主题切换均须遵循同一规范。

2026-11-06 在 Windows、Qt 6.11.1、RelWithDebInfo 下编译通过，27 项主题与控件测试通过，字体继承、显式字号和绘制一致性的 3 项检查同时通过 Windows 原生运行。隔离验证中的实际菜单恢复为 Segoe UI 10pt、常规字重、25px 行高，与按主干字体规则初始化的同一菜单截图完全一致。使用临时配置和工程检查 Dark / Light 在 100%、150%、200% Qt 缩放下的主窗口、Inspector、蓝图、时间轴、设置、Assistant、日志、菜单、提示、Meter 与曲线，以及自定义字体主题的切换和恢复。截图和字体采样位于 `.temp/typography-review/font-restored-*`；完整界面的缩放检查使用真实 Qt 控件的 offscreen 渲染，原生菜单检查使用 Windows 平台，未覆盖实际多屏 DPI 或 macOS。

## 布局与绘图尺寸

2026-11-07 起布局采用“全局档位 → 组件推导”两层。主题只拥有 18 个全局档位，`tokens.metrics` 也只接受这些键；其他组件、图表与 Dock 尺寸由 `ThemeMetricsDerivation` 统一推导，Dark / Light 共用。

**Preferences → Appearance → Theme Configuration → Spacing & Sizing** 按 Spacing、Corner Radius、Border Width、Control Height 和 Icon Size 分组列出下表的 18 个基础尺寸。分类标题沿用 Shortcuts 表格的固定分组，组内显示档位名称。表格上方与 Colors 相同，左侧为分类选择（默认 All categories），右侧为搜索框，搜索覆盖尺寸名称、分类、用途说明及尺寸键；某分类下没有匹配项时整组隐藏，全部不匹配时显示 No matching dimensions.。悬停在该行任一单元格可查看其用途，直接在 `Value` 列编辑，对照 `Theme Default` 列的原始值。两列都以 Editor Scale 为 100% 时的逻辑像素表示。修改按主题和尺寸键保存在 `Appearance/ThemeMetrics`，同一主题的所有色卡共用。选中尺寸行后，`Reset Selected` 恢复该项，`Reset All` 恢复此主题的全部尺寸。Colors 和 Spacing & Sizing 的三列默认等宽，可拖动表头分隔线调整列宽，双击分隔线恢复均分。

| 档位 | 主题键 | Harken |
|---|---|---|
| 间距 | `spacing.compact/xSmall/small/medium/large/xLarge` | 2 / 4 / 8 / 12 / 16 / 24 |
| 圆角 | `radius.compact/small/medium/large` | 2 / 4 / 6 / 8 |
| 线宽 | `border.width`、`border.accentWidth` | 1 / 2 |
| 控件高度 | `control.compactHeight`、`control.height`、`control.largeHeight` | 20 / 20 / 32 |
| 图标 | `icon.small`、`icon.regular`、`icon.large` | 16 / 20 / 24 |

2026-11-08 在档位之上增加布局职责层 `ThemeMetrics::layout`，业务和 QSS 只能按职责取值，不能直接挑选间距档位：

| 职责 | 取值（Harken） | 使用边界 |
|---|---|---|
| `panelPadding` | 8 | 所有 Dock 面板、设置页与内容页的内边距；搜索栏与内容块同样四边一致 |
| `sectionGap` | 8 | 同一面板内区块之间 |
| `controlGap` | 4 | 同一行内控件之间、控件内部组成部分之间、表单行之间 |
| `tightGap` | 2 | 图标组、工具按钮组等紧凑排列 |
| `fieldHeight` | 20（控件高度档位） | 普通下拉框、输入框、数值框、按钮和行内重命名编辑框等基本控件等高。字段内的下拉箭头使用小图标 |
| `rowInset` | 2 | 行内控件上下留白 |
| `rowHeight` | 24 = 字段高 + 上下留白 | 树、列表、表格、表头的行；字体较高时取字体高加上下留白 |
| `sectionHeaderHeight` | 26 = 行高 + 2 | Explorer 的 Assets / Resources、Inspector 与其他折叠分节（各层级一致）、Inspector 分类 Tab、GroupBox 标题区 |
| `indent` | 24 = 图标 + 控件间距 | 折叠分节内容的缩进；分节标题左侧不缩进，chevron 贴左，字段名与分节标题文字左对齐，嵌套分节逐层增加一列 |

Explorer 的 Assets / Resources 与 Selection Editor 的 Content / Transition 共用面板分区（`PaneSection` / `PaneSectionStack`）：带首要边界外框，标题居中，分区间 1px 边界可拖动调高，收起后让出空间并记住尺寸；标题只有底边线，首个分区上方由外框、其余由分隔边界提供上边线，切换按钮铺满标题栏，悬停时 `interaction.hover` 覆盖整个标题，鼠标为手形。Inspector 与设置表单按“块”排列：字段行高等于字段高，行与行之间、分节内容的上下边距都是控件间距，因此字段行与表格等块状内容离分节标题的距离一致，行距与树和表格的行高同为 24。蓝图节点行、标题栏窗口按钮宽、Fader 最小高度和 Timeline 标尺高度不随字段高收缩，分别取行高或较大控件高度推导。重命名编辑框高度为字段高并在行内居中，横向起点退回边框与 `QLineEdit` 固有文字边距，编辑时文字位置不变。

Dock 标签栏以 `chrome.titleBarHeight` 为行高基准，默认总高 30 个逻辑像素，字体较大时可随内容增高。每个 Dock 组只在当前展示的页签顶部画线，紧贴外框内沿。焦点所在组的顶线和页签文字使用激活色，其他组当前页签的顶线使用激活色乘 35%（89/255）的 Alpha，与焦点组区分主次。失焦页签文字使用主要前景。页签之间的竖线和标签栏底线均使用 `global.background.border.panel`，默认宽 1 个逻辑像素。底线贯穿未展示页签、空白区和按钮下方，仅在各组展示页签下方断开，让页签与 Dock 内容区的 `panel.background` 底色连成一片。未展示页签使用标签栏的 `shell.headerBackground`，悬停时叠加 `interaction.hover`。标签图标、关闭、固定和标签菜单按钮在整行内垂直居中。标签图标与蓝图工具栏共用 `iconExtent`，同行按钮使用 `controlHeight` 方形背景，默认均为 20 × 20 个逻辑像素，上下各留 5 像素。标签文字统一使用底部紧凑内距校正基线。

普通页签、Inspector 当前分类与设置侧栏当前项承接 `content.background`，与分类内容区相接。未选页签按所在分区层级取 `header.primary` 或 `header.secondary`。横排只在当前页签左右画 `global.background.border.zone`，Preferences 和 Project Settings 的侧栏只在当前分类上下画线，整列（含最后一项以下的空白和侧栏滚动条区域）统一取 `header.primary`，不露出面板底色。Explorer Assets 中相邻分组行之间的 1 像素分隔取 `content.background`，与树的底色相同，呈现为缝隙而非边框。当前项朝向内容区的一边开口，贴到外框的一侧共用外框。Inspector 和设置侧栏借用 Dock 外框。Inspector 的页边距使用 Content，`global.background.border.zone` 包住使用 Fields 的可滚动字段区。Theme Configuration 的外框包住整个字段编辑分组，当前页签与框内底色共用 Fields。上方的 Appearance 表单沿用外层 Content。

主窗口、浮动窗口与对话框标题栏共用 `TitleBarBase`，由它负责背景绘制、标题栏与窗口按钮尺寸，以及主题、字体、屏幕和最大化状态变化。窗口按钮基于 `QAbstractButton`，尺寸只由标题栏根据主题壳层尺寸和内容高度设置，不继承表单 `QPushButton` 的字段高度限制；QSS 只声明其视觉状态。各类标题栏按菜单、项目名或对话框名称计算所需的内容高度。

`ThemeLayout::Space` 只剩 `None / Tight / Control / Section / Panel`，原 Medium / Large / XLarge 不再对业务开放；QSS 也不再提供 `@spacing*@`，改用 `@panelPadding@`、`@sectionGap@`、`@controlGap@`、`@tightGap@`、`@rowInset@`、`@fieldHeight@`、`@sectionHeaderHeight@` 与控件文字左右留白 `@textPadding@`。工具条类区域统一为左右面板内边距、上下紧凑间距。主窗口菜单栏、浮动面板和对话框的标题栏共用 `chrome.titleBarHeight`，默认 30 个逻辑像素。主窗口工具栏以 `chrome.mainWindowToolBarHeight` 为最低高度，默认 36 个逻辑像素。左、中、右三组控件中最高的可见控件决定内容行高度，包含控件自身的边框。内容行在工具栏顶部分隔线内侧与底边之间垂直居中，上下各保留紧凑间距。空间不足时整行增高。字体或菜单项需要更多空间时，标题栏按内容增高。HarkenStyle 将 `QToolBar` 的条目边距和框架宽度设为 0。蓝图画布节点内部行保持世界坐标中的原有密度，不套用面板行高。

主窗口工具栏的底色取 `local.toolbar.background`，默认继承 `global.background.panel`，平台、语言和布局选择器共用 `ToolBarComboBox`。平台和布局选择器的悬停提示分别为 `Current audition and work platform` 和 `Select editor layout`。Data Capture 可启动时，悬停提示和无障碍描述会列出本地预览或远程应用名称以及当前状态。采集期间显示正在采集的目标。选择器与 Remote Connection、Data Capture 按钮共用工具栏控件高度，基准是 `fieldHeight + controlGap`，默认 24 个逻辑像素，并至少容纳字体和图标。Remote Connection 和 Data Capture 按钮为正方形，图标使用 `iconExtent`，默认 20 个逻辑像素。选择器使用直角，窗口变窄时可收缩文字区域，为按钮、边框和下拉箭头保留空间。工具栏选择器和按钮使用 `local.toolbar.control.background` 和 `local.toolbar.control.border`，默认分别继承全局 Button 的底色和边框，选择器文字和箭头取 `global.foreground.primary`。悬停时两者都在各自底色上叠加 `global.overlay.hover`。工具栏选择器展开或获得键盘导航焦点时也显示该叠加色。鼠标操作收起弹窗后，指针移开即恢复常态底色。平台和语言弹出选项列表，布局弹出操作菜单。

工具栏中央按阅读方向依次排列播放源开关、Play、Stop、Reset，组容器透明，各控件独立绘制底色和边框，颜色与选择器共用。Play 和 Stop 与选择器等高。播放源开关与 Reset 的内容高度取基本控件高度和普通图标尺寸中的较大值，两行平分内容区。边框另计，调整线宽不改变行高和字号。默认缩放下，Play 和 Stop 为 32 × 26，Reset 为 28 × 22，播放源开关高 22，其中上下边框各 1、每行高 10，单位均为逻辑像素。播放源开关只在打开工程时显示，上下两行为 `Original` 和 `Converted`，悬停提示为 `Current playback source`，点击某一行即切换到该模式；也可用 Tab 键聚焦，按上下方向键切换到上一行或下一行，按空格在两行间切换，聚焦期间未选中行叠加 `global.overlay.hover`。当前行为圆角底块，Original 取 `local.toolbar.original`，Converted 取 `local.toolbar.converted`，文字取 `global.foreground.opposite`；另一行文字取 `global.foreground.secondary`，悬停时叠加 `global.overlay.hover` 并改用主要前景。两行文字为 Caption 字体加粗，默认字号为 9 个逻辑像素，随界面缩放。按钮宽度至少能容纳图标和左右边框。播放、停止、重置、远程连接和采集按钮共用普通图标按钮的悬停与按下反馈。可用按钮在当前底色上叠加 `global.overlay.hover`，播放中的 Play 在自身底色上叠加 `local.toolbar.play` 的浅色，已连接的 Remote 和采集中的 Capture 分别使用 `local.toolbar.remote` 和 `local.toolbar.capture` 作为状态底色。这一组最外侧使用 `radius.medium` 圆角，默认 6 个逻辑像素：播放源开关显示时圆角落在开关外侧，隐藏时落在 Play 外侧；Reset 外侧始终为圆角。相邻控件之间各留 1 个逻辑像素的空隙，露出工具栏背景。

组件层字段（如 `timeAxis.labelPadding`、`table.footerHeight`）保留各自语义名称，值由档位推导，不再是主题键。跨组件语义相同的字段已合并：分节标题高度、Inspector 行高和表头高度统一使用 `controlHeight`；表格按钮与 Inspector 槽位高度使用紧凑控件高度；复选框尺寸使用小图标；对象图标与导航 chevron 合并为 `iconExtent`；弹出项文字边距与控件文字边距合并；Inspector 与表单的列比例合并为 `form` 的 3 : 7；参数与通用 Slider 槽厚合并；Timeline 与时间轴的刻度长度（4 / 8）和标记手柄带高合并。Qt-ADS 不再有独立尺寸结构，适配器直接读取档位，Dock 分隔条与通用分隔条同宽。

窗口、对话框、面板、卡片和启动窗口的首选尺寸，以及 Curve / Meter / Waveform 的标签框与偏移，属于组件常量：写在推导代码中并随界面比例缩放，不进入主题合同；能对应档位的线宽、圆角、内边距直接取档位。启动窗口底部内容的左右留白使用 `startup.contentPaddingX`，由 `spacing.xLarge` 推导（默认 24）；上下继续使用 `layout.panelPadding`（默认 8），随主题和界面比例更新。主窗口最小宽高不随比例变化。列比例、网格数量、渐变色带位置和颜色映射参数不是界面长度。Waveform 的颜色映射、Meter 渐变色带位置和 Curve 离散引导线 Alpha 属于颜色表达，仍可在领域视觉文件中设置；其他领域尺寸键均按未知键拒绝。

原来的几何一致性校验（开关内部空间、端口命中范围、提示宽度上下限等）随推导失去意义，加载时改为校验档位本身：间距、圆角与线宽不得为负，控件高度与图标尺寸至少为 1。

`ThemeManager::bindMetrics` 先应用当前快照，再以目标 QObject 的生命周期订阅完整主题变化。`ThemeLayout` 为布局边距、间距和 spacer 提供相同入口，spacer 删除时同时断开绑定。绑定在创建布局或控件时建立一次；刷新函数直接设置尺寸，不重复注册绑定。纯颜色预览沿用 `appearanceChanged`，不执行尺寸绑定。

长度使用 Qt 逻辑像素，字体仍使用字体职责中的 pt。窗口首选大小用于首次布局，用户拖动后的窗口大小不在每次主题切换时强制恢复。

检查器表单、列比例、装饰槽、分节、设置、参数控件和窗口壳层在现有控件上更新几何。蓝图节点和连线先通知 Graphics Scene 几何变化，再更新测量与绘图缓存；端口绘制与命中区域共享尺寸。时间轴与 Source 波形视图的手柄矩形共用计算入口，波形绘制与幅度刻度共用带显式留白的范围计算。Assistant 的换行宽度、高度测量和实际布局使用相同边距。菜单尺寸由字体、图标和 padding 共同决定。

以下为档位收束前的历史验收：2026-11-06 在 Windows、Qt 6.11.1、RelWithDebInfo 下，编辑器和测试目标构建通过，142 项相关合同测试通过，覆盖主题候选校验、输入与手势保留、布局与 spacer 生命周期、时间轴绘制和命中几何。QSS 归属检查通过，样式表的 113 个令牌均有解析入口。隔离工程分别在 offscreen 和原生 Windows 平台生成 42 张真实窗口截图，检查 Dark / Light、170 个基础尺寸增至约 1.5 倍，以及恢复默认值后的界面；覆盖主窗口、检查器、蓝图、时间轴、设置、选色器、About、Assistant、Meter、曲线、日志和菜单。动态切换保留输入选择与检查器控件，About 的标题栏与 Logo 均计入布局范围。证据位于 `.temp/metrics-review/`，测试结果位于 `.temp/metrics-tests.xml`。这是主题尺寸与生命周期验证，字体未随该探针放大，不等同于完整 UI 缩放验收；已有蓝图位置保持原坐标，较大的节点主题可能需要用户重新排列，自动布局的尺寸来源已经统一。

## 界面缩放

入口为 **Preferences → Appearance → Editor Scale**，使用不可编辑的预设下拉框。按用户指定提供 11 个百分比：**50%、60%、70%、80%、100%、125%、150%、175%、200%、250%、300%**，默认 100%。显示、实际尺寸和持久化使用相同的预设百分比。旧设置中的有效百分比加载时归入最接近的预设百分比，超出范围时归入 50% 或 300%。

**Zoom In / Zoom Out** 快捷键与设置使用同一份状态，View 菜单不提供 Appearance 子菜单。`Ctrl + =`、`Ctrl + +`（含数字键盘）放大一档，`Ctrl + -`（含数字键盘）缩小一档；macOS 使用 Command。快捷键可在 Shortcuts 中修改，到达上下限后停止；不绑定 `Ctrl + 0`。选择 100% 即可恢复默认大小。设置和快捷键立即应用并保存，不需要重启。该值继续保存在用户设置的 `Appearance/GlobalUIScale`，不属于主题或色卡；切换主题、切换色卡、接受或取消颜色预览都保留当前比例。

主题继续提供基础尺寸和 pt 字号。`ThemeManager` 保留未缩放的候选快照，每次发布时只按比例缩放 18 个全局档位，再重新推导全部组件尺寸，派生值之间始终保持一致，也不会因往返调整累积误差。蓝图节点使用世界坐标，节点尺寸从未取整的基础档位按比例做浮点缩放。`FontManager` 在解析字体时应用同一比例；主题字号和用户显式设置的面板字号仍保存基础值，不把放大后的字号写回设置，基础字号下限在缩放前应用。整数像素尺寸在显示边界取整，正尺寸至少保留 1px，浮点绘图长度保留精度；列比例、时间、计数、音量和未指定尺寸的哨兵值不随界面缩放变化。

已有控件通过主题、尺寸和字体通知更新布局与绘制。缩放设置会同步反映外部修改和恢复默认值；打开的颜色编辑器保留预览及编辑状态。颜色预览取消只恢复配色，不回滚其间独立修改的缩放比例。

主窗口的最小宽高属于窗口外框约束，不参与 Editor Scale。实时缩放及重启均保留用户的普通窗口尺寸与最大化状态，沿用原有的选屏、屏幕边界限制和启动居中规则，避免内容缩放抬高窗口下限并污染保存的尺寸。

蓝图的项目坐标与画布缩放比例保持独立。界面比例作用于视图变换，节点内的控件尺寸配合局部变换避免重复缩放；节点之间的世界坐标距离、已保存位置和网格吸附坐标不被改写。连线与命中测试使用同一世界几何，画布自身的滚轮缩放仍以独立比例计算。时间轴时间、曲线数据和其他项目业务坐标也不转换为放大后的显示像素。

历史验收：调整为最初 10 档预设之前，2026-11-07 在 Windows、Qt 6.11.1、RelWithDebInfo 下，编辑器与测试目标构建通过，155 项相关回归通过，覆盖设置持久化、预览事务、字体与尺寸同步、输入选择、编辑手势、蓝图世界坐标，以及主窗口、浮动面板和模态弹窗的快捷键分发。默认快捷键别名随修改、清除和恢复同步，冲突检测包含别名；主键盘 Shift 加号另外通过向隔离窗口发送原生 Windows 按键消息验证。结果明细见 `.temp/scale-vscode-validation-summary.json`，原生键盘探针为 `.temp/zoom-native-keys.cpp`。

历史几何验收：此前使用隔离设置与工程，在原生 Windows 平台检查 Harken 的 Dark / Light 在约 23%–430% 的旧范围内的实际窗口，并检查已有控件连续放大至最高档后恢复默认，生成 191 张截图及几何采样，位于 `.temp/scale-review/vscode-native/`。About、新建项目、颜色编辑器和设置另有原生及 offscreen 的 56 张截图，每个平台检查 20 个窗口状态和 44 项控件可达性，确认窗口受屏幕范围约束、内容可滚动，输入选择和控件实例保留；记录位于 `.temp/scale-geometry-review/vscode-native/` 与 `vscode-offscreen/`。当时的 QSS 归属检查与 `git diff --check` 通过；未覆盖多屏 DPI 切换或 macOS。

2026-11-07 调整为最初 10 档预设后，编辑器与测试目标重新构建通过，57 项相关回归通过，覆盖主题尺寸、设置持久化与预览事务、快捷键分发和蓝图坐标。测试结果位于 `.temp/scale-presets-tests.xml`。

2026-11-07 根据实际截图反馈重新检查后，修复了此前验收遗漏的显示与生命周期问题：原生样式初始化期间，列表可能先按纯文字高度缓存行位置，随后按带留白的完整高度绘制，造成文字重叠；现在统一在样式初始化完成后更新项目布局。菜单勾选标记使用主题图形及尺寸。参数 presenter、组件配方布局、Mixing 与 Transition 在结构不变时直接更新几何，不再因缩放销毁布局、隐藏编辑器或结束输入。Inspector 绑定图标、范围分隔符、排练行、对象引用边距和字段列宽均实时读取尺寸；Notes、自定义 Timeline 行高与标题列宽按基础尺寸保存，活动尺寸拖动随缩放重新建立基准。蓝图拖线预览同步刷新端点与主题线宽。添加平台、采样率范围弹窗的表单可滚动，操作按钮保持可达。

本轮编辑器和测试目标构建通过，155 项相关回归全部通过，结果为 `.temp/scale-audit-tests-final.xml`。新增的列表回归读取实际绘制矩形，检查新建控件和已有控件的行不相交，避免仅查询 sizeHint 而漏掉缓存行位置错误。实际检查覆盖全部 10 档预设、Dark / Light、初次创建、连续往返及保留中的编辑；Windows 原生及 offscreen 分别检查设置页、搜索、平台与语言配置、采样率弹窗、Inspector、Notes、Mixing、Transition、Timeline、Meter 与监视曲线。蓝图还在原生 DPR 1.25 下检查缓存与活动控件、四种流向、六种字段、标题编辑、端口命中，以及真实按住滑块时使用缩放快捷键。完整 Studio、菜单、Assistant、日志、颜色编辑器及 About 的原生截图位于 `.temp/scale-review/audit-native/`，最终动态更新复核位于 `audit-final-dynamic/`；专项记录位于 `.temp/scale-style-audit/final/`、`.temp/blueprint-scale-audit/`、`.temp/settings-scale-audit/fixed-*/`、`.temp/settings-range-audit/fixed-*-isolated/` 和 `.temp/surface-scale-review/drag-final/`。QSS 归属检查及 `git diff --check` 通过；没有覆盖实际多屏 DPI 切换或 macOS。

随后增加 70% 档位，设置下拉框和缩放快捷键共享的预设增至 11 档，默认仍为 100%。编辑器与测试目标重新构建通过，6 项相关回归通过，覆盖主题缩放、尺寸边界、设置持久化与预览独立性、窗口快捷键分发；结果位于 `.temp/scale-70-tests.xml`。

提交 PR 前同步 main，波形预览边距迁入共享 PreviewField，曲线字体与标签避让规则接入 CurvePlotGeometry；主线新增的拖动边框读取主题边框尺寸。合并后编辑器与测试目标构建通过，157 项相关回归全部通过，包含滤波器预览随平台切换及图形编辑手势，结果为 `.temp/scale-pr-tests.xml`。QSS 归属检查及其 6 项脚本测试、PR 模板和 DCO 检查通过。

PR 审查后补充修复：Assistant 在原消息和待确认控件上更新字体与富文本，保留文字选区、输入状态、当前可见消息及消息内的相对阅读位置；原本位于底部时继续跟随底部。富文本在字体、缩放或表格边框颜色变化时重新生成，无关颜色预览跳过 Markdown 解析。启动窗口按目标屏幕的可用区域限制尺寸，优先压缩插图高度，长项目名和状态文字省略显示，保持关闭按钮、进度和状态区域可见。Windows CI 中的颜色预览测试在初始布局完成前记录几何基线，现改为激活布局后记录，保留全部原有断言。

本轮编辑器与测试目标构建通过，162 项相关回归全部通过（`.temp/scale-pr-review-regression.xml`）；另将 `ThemeMetricsMigration` 单独运行，18 项全部通过，覆盖 CI 的独立进程初始化路径（`.temp/scale-pr-review-focused.xml`）。两项新增的状态保留与窗口边界回归同时通过 Windows 原生运行，启动窗口覆盖全部 11 档比例及长项目名（`.temp/scale-pr-review-native.xml`）；QSS 归属检查及其 6 项脚本测试通过。原生运行采用隔离桌面，未覆盖跨显示器 DPI 切换。

主窗口恢复检查先复现了大比例抬高最小高度、关闭后保存变大尺寸的问题，随后移除窗口最小宽高的内容缩放。普通窗口与最大化窗口在全部 11 档比例下的关闭重建检查通过离屏及 Windows 原生运行。另以真实 HarkenStyle、独立设置目录和 44 个原生进程完成 22 组“缩放并保存 → 退出进程 → 冷启动”检查，尺寸、窗口状态与启动居中位置全部一致；例如 1100×700 的普通窗口在 300% 下仍以相同尺寸和位置重开。结果位于 `.temp/scale-window-restart-native.xml` 与 `.temp/scale-window-probe/run-291964d89e754ef68b0753c790664a66/summary.json`。

最终编辑器及测试目标构建通过，164 项相关回归全部通过（`.temp/scale-window-pr-regression-final.xml`），另有 5 项工作区生命周期测试独立通过（`.temp/scale-window-workspace-tests.xml`）。

额外的跨套件同进程组合暴露了测试隔离问题：先运行 `WorkspaceToolLifecycleTest`，再运行 `EditorDockLayoutTest.ColorRefreshPreservesBlueprintEditorsAndStructureRefreshReplacesThem`，后者全局收集隐藏编辑器的断言失败；不运行本次新增用例也可复现。新增窗口回归与该蓝图用例一起运行通过，工作区的 5 项测试独立运行也通过。结果分别为 `.temp/scale-window-existing-isolation.log`、`.temp/scale-window-isolation.log` 和 `.temp/scale-window-workspace-tests.xml`，没有改动这些既有用例或对应业务代码。

另外记录一项与缩放无关的既有布局问题：Transition 状态栏徽标和计数在 100% 下也会因 `QSizePolicy::Ignored` 与零 stretch 收缩为零宽。本次保持该部分原状；它不属于上述缩放修复的通过项。

## Harken 颜色职责

Colors 按职责键的前两段显示分组表头，每个分组占一行。`Global.Foreground` 下的 `Title` 对应 `global.foreground.title`，`Global.Background` 下的 `Shell.Header` 对应 `global.background.shell.header`。内置目录依次列出 Foreground、Background、Component、Overlay、State、Series 六个全局分组，再列出 `Local.Toolbar` 等局部分组。绘制时按职责的实际绑定取色。

| 职责 | 主题键 | 使用边界 |
|---|---|---|
| 主要前景 | `global.foreground.primary` | 字段名与字段值、只读有效值、普通正文、菜单文字、顶部项目名称、蓝图对象名称、AI 空状态气泡与提示文字，以及常态操作图标；节点字段名与值一致 |
| 次要前景 | `global.foreground.secondary` | 注释说明、表格列头、输入占位提示、其他空状态、坐标刻度、单位、状态栏摘要、日志类别、继承引用和面包屑 |
| 标题前景 | `global.foreground.title` | 已加粗的分节与分组标题，包括 Inspector section、Explorer 的 Assets / Resources、设置与偏好标题、GroupBox、模板标题和表格内部的分组条目 |
| 禁用遮罩 | `global.overlay.disabled` | 叠加在不可用控件上的半透明层，Alpha 决定强度。禁用时文字、边框、底色、填充和图标各自保留原有颜色，按“原色叠上遮罩”换算：样式表以 `@disabled:<令牌>@` 引用换算后的颜色，代码绘制与 Qt 调色表 Disabled 组、SVG 图标的 Disabled 模式走同一换算。Dark 默认 `#9C111316`（面板底色、Alpha 156）、Light 默认 `#B4EEF2F6`（面板底色、Alpha 180）。原 `text.disabled` 及 `qtPalette.disabledText / disabledButtonText / disabledHighlight` 渲染键已删除，不做迁移，主题包和已保存设置中出现时直接忽略 |
| 激活 | `global.state.activated` | 控件激活、焦点与强调边框、曲线编辑点与手柄激活、焦点 Dock 组的当前页签，以及偏离默认值的参数滑块填充段（表示该值改动过、可恢复默认） |
| 激活底上的前景 | `global.foreground.opposite` | 以激活色实心填充的控件内的文字与单色图标 |
| 工作区 | `global.background.workspace` | Dock 背板，显示在面板间的缝隙和关闭全部面板后的空区 |
| 窗口栏位 | `global.background.shell.header`、`global.background.dock`、`global.background.shell.footer` | Main shell header 用于主窗口、浮动窗口和对话框的标题栏及主菜单栏；Dock header 用于 Dock 标题栏、Dock 页签行和自动隐藏侧栏，Dark 为 `#1B1D21`，Light 与一级标题同色 `#DCE4EC`；Main shell footer 用于窗口底部的日志状态栏 |
| 面板、内容区、字段区和画布 | `global.background.panel`、`global.background.container.content`、`global.background.container.fields`、`global.background.container.canvas` | Panel 用于 Dock 面板及对话框主体。Content 用于面板内的分类页、树、列表、Information 正文和 Assistant 对话记录。Fields 用于分类页中由分区边框包住的表单和属性编辑区；没有外框的表单分组、Preferences 与 Project Settings 的普通分组、Effect 编辑器参数区和添加平台对话框沿用所在面板或内容区的底色。输入控件本体使用 `global.component.input.background`。Canvas 直接控制曲线、仪表、波形和时间线的空画布，并为轨道正文和蓝图局部画布提供默认底色，Dark 为 `#08090A`，Light 为 `#FFFFFF` |
| 面板内页签 | `global.background.container.content` | Inspector 的 Basic、Route 等分类页签和 Preferences、Project Settings 的侧栏当前分类与各自的内容区使用 Content。具体属性编辑区与 Preferences 中完整围框的 Theme Configuration 使用 Fields，相关边线使用分区边框 |
| 分区标题 | `global.component.header.primary.background`、`global.component.header.secondary.background` | 一级分区标题取 Primary，嵌套分区标题取 Secondary |
| 表格外壳与正文 | `global.component.table.background.shell`、`global.component.table.background.content` | Shell 用于列头、表尾操作栏和图表固定标尺带。Table content background 用于数据行、单元格和表体留白，默认与 Content 同色，可独立调整。普通表格行列靠分隔线区分 |
| 表格边框 | `global.component.table.border` | 表格本体的外框、表头、表尾、分组和行列分隔，表体与滚动条之间的边线，以及曲线、仪表、时间线和波形的边框与分隔线。Dark 默认 `#2A2D31`，Light 默认 `#8D9EAF` |
| 图表外壳 | `global.component.table.background.shell` | 衰减与绑定曲线、混合曲线和仪表的绘图区四周均使用 Shell，包括无刻度的留白和四角。时间线、波形的固定标尺带、滚动区角块及缩放滚动条底色使用 Shell。实际绘图区使用 `global.background.container.canvas` |
| 时间线轨道 | `local.timeline.track.background.header`、`local.timeline.track.background.body` | 轨道头默认继承 Fields，正文默认继承 Canvas。两项只给实际轨道行上色。Segment 没有轨道时，两列均显示全局 Canvas；有轨道时，最后一行下方的留白也显示 Canvas。滚动区在全局 Shell 上叠加滚动条轨道色，透明轨道显示 Shell 底色 |
| 时间线剪辑 | `local.timeline.clip.background`、`global.foreground.primary` | 剪辑优先使用项目对象色，其余使用 Clip 底色。悬停与选中时增强该颜色的不透明度，标题使用主要前景色 |
| 时间线标记 | `local.timeline.marker.entry`、`local.timeline.marker.exit` | Segment 的标记栏可添加 Entry 与 Exit。已有工程的 Custom 标记仍会绘制，缺省使用主要前景色 |
| 浮层 | `global.background.raised` | 菜单、下拉选项列表、浮动刻度读数与平台对比弹窗 |
| 悬停叠色 | `global.overlay.hover` | 菜单栏中仅悬停的标题、普通和强调按钮、工具栏选择器、参数滑块手柄、Explorer 分组标题、树行和页签共用。叠色的 Alpha 决定原底色的可见程度。滑块手柄按住拖动期间继续显示叠色 |
| 选中背景 | `global.component.selected` | 展开的菜单标题、弹出菜单中的当前命令、下拉框弹出列表的当前项、输入框与文本区中的文本选区、树和列表中的数据行与表格单元格使用选中底色（用于在多个并列条目中选择）。页签、Dock 页签与设置侧栏当前分类的当前项属于切换而非选择，不铺选中底色；其中只有 Dock 页签的文字使用激活色，普通页签、Inspector 分类页签与设置侧栏当前项的文字使用主要前景。选中与激活可同时存在。Dark 默认为 `#2B5275`，Light 默认为 `#C2D4EC`。选中只改变底色，不改变文字和图标颜色；文本选区的文字使用主要前景，Qt 调色表的 Highlight / HighlightedText 同样取选中底色与主要前景，强调图标改用调色表的 Accent；树行的文字与图标始终按同一规则取色：禁用为禁用前景，带状态色的音源保持状态色，其余为主要前景。Explorer 与 Hierarchy 的对象树在试听目标行右侧显示使用主要前景色的耳朵图标。点击可切换试听锁定，锁定时耳朵背景使用 `local.toolbar.lockAudition`，图标使用 `global.foreground.opposite`。耳朵按钮沿用图标按钮的紧凑圆角和悬停叠色 |
| 拖放叠色（Drop overlay） | `global.overlay.drop` | 可接收拖放的树行、Resources 分节标题和蓝图节点上叠加的半透明底色；行内文字与图标保持可见，不画左侧强调条 |
| 高亮渐变（Highlight overlay） | `global.overlay.highlight.first`、`global.overlay.highlight.second` | 高亮渐变的首尾两色，中间由渐变过渡。主工具栏上缘光带、实时频谱和蓝图节点选中描边默认继承这两项。所有调节缝隙的悬停与拖动高亮直接使用这两项，沿缝隙方向从 First 渐变到 Second，两端淡出，包括 Dock 面板之间、Inspector 内嵌分隔、各区边框分隔条、表格列宽与行高调节线、自绘表格表头列宽调节、表格底部调节边、时间线轨道高度与轨道头宽度调节。高亮叠加在原有边框或底色之上，两端淡出处露出原边框，不替换边框颜色。宽于边框的缝隙（Dock 面板之间、Inspector 内嵌分隔、时间线轨道头与画布之间）只在中间画线，时间线轨道头的高亮从标尺顶部连续画到底部，线宽为缝隙宽度减去两侧对称的留白，留白取 `(splitterExtent - borderWidth) / 2` 取整，默认 4 像素的缝隙中线宽 2 像素。默认 Alpha 为 90%，消费方另需的透明变化按各自的 Alpha 比例叠乘。Dark 为 `#E63DBA4E` 至 `#E62A7FD4`，Light 为 `#E6007B8B` 至 `#E6326EB4` |
| 环境光（Bloom overlay） | `global.overlay.bloom` | 从主窗口和浮动面板窗口底部向上晕开的环境光，数据画布保持中性。Dark 为 `#003393E5`，Alpha 为 0。Light 为 `#1F33A5E5` |
| 框选（Lasso overlay） | `global.overlay.lasso` | 曲线、时间线和蓝图的框选共用同一画法：1px 虚线边直接使用该色，填充按 48/255 叠乘。Dark 为 `#968CBAE8`，Light 为同一色相加深后的 `#965E8FCB` |
| 面板与面板内分区边框 | `global.background.border.panel`、`global.background.border.zone` | Panel 用于 Dock 面板外框、Dock 标题栏和主窗口栏之间的边线。Zone 用于面板内的分区外框及内部分隔，包括 Explorer 树视图、Inspector 字段区、普通画布与蓝图内部的工具栏、状态栏和嵌入仪表分隔线。蓝图面板的外框由 Dock 绘制 |
| 时间线边框 | `global.component.table.border` | 控制 Timeline 外框、标尺与滚动区分隔、轨道行线及 index 列右边线。调节竖缝左右有边，上下端开口 |
| 网格与刻度 | `global.component.grid` | 时间线的秒刻度、节拍网格和幅度刻度直接使用全局 Grid。曲线的刻度短线与坐标网格也使用此色。Meter 使用默认继承此色的 `local.meter.grid`。波形的时间与幅度刻度使用全局 Grid，幅度网格使用该色的 100/255 透明度。刻度文字使用前景色 |
| 标记 | `global.state.marked` | 仅其他平台有覆写的平台标记、自定义快捷键、已自定义的外观值，以及离散网格预演命中行的轴单元格 |
| 结果与诊断 | `global.state.success`、`global.state.warning`、`global.state.error` | 发布成功、带警告完成、失败、无效引用等状态，蓝图拖线时合法与不合法的目标端口，以及时间序列状态标记、阈值线与 Monitor 游标精度。窗口和 Dock 的关闭按钮在悬停时使用错误色，按下不另改颜色 |
| 播放状态与停止操作 | `global.state.playing`、`global.state.stop` | Playing 用于预览播放头、蓝图播放节点的描边和连线。Assistant 的停止生成直接使用全局 Stop，Toolbar 的停止播放默认继承全局 Stop，可在 Toolbar 局部覆盖 |
| 滚动条 | `global.component.scrollbar.thumb`、`global.component.scrollbar.track` | 面板、画布和控件内的滚动条滑块与轨道。轨道默认透明，显示下层底色 |
| 分段开关当前项 | `global.component.selected` | Loop 等分段开关的当前项直接使用选中底色。数字、箭头和段文字使用主要前景 |
| 滑杆填充 | `global.component.slider.fill.start`、`global.component.slider.fill.end` | global.component，Slider fill。滑杆和推子从 0 到当前值的填充段，从 Start 渐变到 End，不区分是否改动过。Dark 从 `#3DBA4E` 渐变到 `#2A7FD4`，Light 两端均为 `#4A95A6`；外部主题未声明时 End 继承 `global.state.activated`，Start 继承 End |
| 滑杆手柄 | `global.component.slider.thumb` | global.component，Slider thumb。滑杆和推子的手柄。Dark 默认 `#C9CED4`，Light 默认 `#5C6B7D`；外部主题未声明时继承 `global.component.scrollbar.thumb` |
| 按钮 | `global.component.button.background`、`global.component.button.border` | 普通按钮、分段按钮和组合命令按钮使用这两项，工具栏的 Control 默认继承这两项。Dark 底色与边框均为 `#34373C`。Light 底色为 `#E8EDF3`，边框为全透明 `#00000000` |
| 输入 | `global.component.input.background`、`global.component.input.border` | 文本、数值、引用等输入字段与复选框，包括表格内嵌字段。可拖动的曲线手柄和任务进度底槽也采用输入底色 |
| 下拉 | `global.component.dropdown.background`、`global.component.dropdown.border` | 普通下拉框本体。Dark 下拉底色与边框均为 `#34373C`，输入框底色为 `#0A0B0D`；Light 下拉与输入初始底色相同，边框 `#8D9EAF` |
| 播放工具 | `local.toolbar.play`、`local.toolbar.stop`、`local.toolbar.reset` | 播放、停止及复位控件。禁用时图标先去饱和为同亮度的灰，再照常叠禁用遮罩 |
| 工具栏 | `local.toolbar.background`、`local.toolbar.control.background`、`local.toolbar.control.border`、`local.toolbar.overline.first`、`local.toolbar.overline.second`、`local.toolbar.remote`、`local.toolbar.capture`、`local.toolbar.original`、`local.toolbar.converted` | 主工具栏表面使用 Toolbar 的 Background，按钮和选择器使用 Toolbar 的 Control 颜色。Overline 是叠加在工具栏上边线上的细光带，从左端的 First 渐变到右端的 Second，两端淡出。远程连接和数据采集开启时使用各自的状态色。Original 和 Converted 是播放源开关当前行的底色，Dark 分别为 `#85E255` 和 `#D4A42A`，Light 分别为 `#A87312` 和 `#326EB4` |
| 分类色（global.series） | `global.series.first` 至 `global.series.seventh` | 区分多个条目，不承担固定对象类型或强度数值语义 |

标记色 Dark 为 `#124A5C`，Light 为 `#CEE2E8`，两张色卡都将该颜色保存为不透明的 RGB。快捷键和外观设置表以标记色色显示自定义项。绘制文字时会按所在单元格的底色检查对比度，低于 4.5:1 时调整文字颜色。默认目录移除了 Information，旧色卡中为此职责保存的自定义颜色迁入标记色，已有标记色设置优先。旧配置中的半透明标记色按所在色卡的主要背景合成为 RGB。

自带职责目录的旧主题可继续用原配色控制自定义值、日志类别、Dock 顶线和工具按钮。主题作者为其中一项显式指定新绘制位置后，该位置采用新配置。

升级时，使用 Harken 职责目录的色卡会清理 `accent.hover` 和 `background.hover` 的旧覆盖，并采用该色卡的 `global.overlay.hover`。这两个键不再是渲染槽位，独立主题目录里的同名绑定也会去掉。

字段名统一声明 `textRole=formLabel`，使用首要文字。普通文本标签可声明 `textRole=primary/secondary/title`；节点内容保留 `nodeContentRole=label/value`，两个绘制位置均绑定首要文字，节点辅助副标题使用次要文字。`roValue` 静态展示值使用首要文字；运行时继承的有效只读数值也使用主要前景，混合或缺失的数值以及整表禁用时按原有状态显示。公共禁用文字规则覆盖普通 QLabel、表格序号与列头、单位及上述文字角色，原生 palette 同步设置 Disabled WindowText。仍需支持查看导航的文字可通过 `dimmed=true` 使用同一禁用色；FX Custom 名称采用此方式，保留双击打开 Effect Editor 的能力。

Sources 语言分组、Inspector 各级 section 与 Explorer 的 Assets / Resources 标题统一使用主题 Body 字号（默认 10 pt）、600 字重、无额外字距。字号统一以 pt 表达，Inspector 标题不再单独使用 11 px 或按嵌套层级改变字重和字距。

常态操作图标使用首要色，包括树节点、折叠分节、表格分组、下拉框和排序的 chevron，binding / attenuation 入口、添加与缩放、重置、新建会话和表格拖拽手柄。分节自定义指示色继续控制装饰边线，chevron 本身使用首要色。禁用图标为原色叠上禁用遮罩，已有激活、选中和强调背景状态保留对应职责。普通 SVG 图标默认从应用级 `ButtonText` 获取首要色，局部文字的次要色不改变其图标归属。

AI 空状态的气泡图标与提示文字使用首要色，输入占位提示和步骤状态保持次要色。Orphaned 媒体状态的图标与文字经用户确认继续使用次要色；默认过渡规则的只读标记仍保留次要色。Orphaned 在 Explorer 的 Assets 树中对 Sound 图标与名称共同着色，Blueprint 对应路径只改变标题文字，不是独立状态图标。

图标职责补正后，编辑器与测试目标构建通过，52 项现有主题、设置、样式和表格测试通过。Dark / Light 代表性实际组件完成 195 项高对比离屏核对，覆盖普通、禁用、激活、连续预览及取消恢复，使用独立临时设置；未覆盖完整工程和原生输入。报告、样张与上述状态图例位于 `.temp/icon-role-review/`。

AI 空状态归入首要色后，追加 3 项现有预览与样式测试通过；实际 AssistantPanel 在 Dark / Light 连续预览及取消恢复中的图标和文字共 14 项检查通过，记录与更新图例位于 `.temp/ai-empty-role-review/`。

Harken 不再开放 `text.muted` 作为独立编辑职责。`textRole=muted` 消费者保留，直接使用 `text.secondary`；2026-11-07 起 `text.muted` 渲染位置已删除。Dark / Light 的标题默认色分别沿用各自首要文字的默认色，标题职责可独立编辑，没有另行指定新的 RGB 值。

2026-11-01 将边界职责收束为首要、次要和刻度线。首要与次要默认值保持，刻度线沿用原 `border.view` 的 Dark `#272E3C` / Light `#B9C5D1`，保留已有网格与主次刻度的透明度层次。`border.view` 和 `section.separator` 的绘制位置直接使用首要边界（2026-11-07 起不再作为独立渲染位置）；Harken 的旧 `border.view` 覆盖值迁移到 `border.tick`，已有 `border.tick` 覆盖优先，其他主题的同名职责不迁移。当时原生表格、组合表格和矩阵表格共用次要边界。2026-12-04 起这些表格的外框与内部分隔统一使用 `global.component.table.border`。Dock、主窗口与 Inspector 内嵌分割器的缝隙使用原有背景色。

Filter 图表与字段共用首要边界外框；两者之间及面板分区之间保留 1px 分隔边界，常态使用首要边界色，启用时悬停使用强调色。拖动命中范围向两侧扩展，不增加可见线宽或布局间距。面板分区任一相邻分节收起后边界不可拖动，也不显示悬停强调色。

Blueprint 内嵌 Meter 的宽度边界及通用表格的列宽边界在悬停时使用强调色，沿用原有 1px 线宽和拖动命中范围；表格覆盖组合表头、原生表头、树表和矩阵表头，固定列和禁用状态不高亮。Notes 通过拖动下边界调整高度，悬停时光标变为上下调整，不绘制角标，下边界颜色不变；右侧滚动条区不画左边框，避免与平台标记混淆。

本次补正按用户决定只重新归类表格描边。GroupBox、菜单、弹出层和独立列表/树视图的边界保持现有绑定，语义归属留待后续确认。

顶层 `CollapsibleSection` 分节标题保留首要色下边线，上边线按布局中的实际位置决定。位于布局内容起点的标题不重复画上边线，Inspector 首个可见标题与容器共用外框；后续标题绘制首要色上边线，与前一节内容分隔。筛选隐藏或恢复前面的分节后，标题随布局移动重新判断边界。普通标题与带自定义指示色的标题共用此规则。Dark / Light 的实际组件高对比离屏检查覆盖展开、收起、筛选后首节变化、重新显示、连续预览、取消恢复及预览/确认一致性，并联合检查容器外框与首个标题交接处只有一像素边线，166 项通过；记录位于 `.temp/section-joined-border-review/`。此前 `.temp/section-border-review/` 仅检查标题自身边线，未覆盖其与容器外框的叠加。

Harken 的所有滑杆和推子使用`global.component.slider.unfill`绘制底轨，Dark 默认 `#292B2F`，Light 默认 `#D3DBE4`，外部主题未声明时继承 `input.background`。旧键 `component.background` 迁入输入底色，不再单独占槽；原渲染键 `slider.track` 改名为 `component.sliderTrack`，不做迁移。填充段由控件自行绘制：从数值 0 所在位置画到当前值，0 不在范围内时取最近的一端（最小值大于 0 时从左端或下端开始，最大值不大于 0 时从右端或上端开始，例如压缩器阈值和限幅器上限）。填充段统一从 `global.component.slider.fill.start` 渐变到 `global.component.slider.fill.end`，不区分是否改动过；当前值恰好为 0 时没有填充段。手柄使用 `global.component.slider.thumb`，悬停和按住时叠加悬停色。禁用时底轨、填充段和手柄都保留原色并叠上禁用遮罩。普通滑杆仍从最小值填充，填充段与手柄同样使用这两项职责。主题包可以通过 `component.sliderTrack` 显式指定滑轨颜色。

滚动条滑块统一使用 `global.component.scrollbar.thumb`：面板、Explorer 项目树、Log 日志区、会话内容区、Timeline / 波形 / Blueprint 画布，以及表格、Notes、普通文本编辑器、下拉选项和弹窗列表内的滑块共用该职责。默认值取原面板滚动条颜色，控件内滑块因此与面板一致。横纵方向、常态、悬停和拖动保持同一职责；原有禁用时隐藏滑块的规则保留。表体与滚动条之间的分隔线使用 `global.component.table.border`。

滚动条调整后编辑器与测试目标构建通过，15 项现有样式与表格测试通过。Dark / Light 下对 16 类代表性滚动区域完成 360 项离屏核对，覆盖实际绘制缓冲区中的预览颜色、原生绘制入口的常态/悬停/拖动、嵌套 Notes 与面板的归属，以及确认、重复预览和取消恢复。记录及高对比样张位于 `.temp/scrollbar-role-review/`；该核对不代表完整工程和原生输入验收。

旋钮没有实际业务页面入口，已删除 `RotaryKnobPresenter`、`RotaryKnobRenderer`、注册与构建项、`knob.indicator` 颜色职责和 `parameter.knobExtent` 尺寸配置。原 EffectParameter 默认展示器改用已有 `SliderWithValue`；恢复 Harken 已保存设置时移除旧旋钮职责覆盖，其他主题的同名职责保留。

本轮范围为分割线、border 与刻度线，不将控制柄、十字参考线、播放头、连接线、定位网点和其他辅助图形重新收纳到三类边界职责。十字参考线退出原先共用的 `border.view` 绑定，保留其 Dark / Light 预设色及独立渲染位置，不新增编辑职责。2026-11-01 曾按用户决定保留 clip 完整描边；2026-11-03 按新的 Timeline 绘制要求取消。`timeline.clipBorder` 与 `timeline.clipSelectedBorder` 因不参与绘制，已于 2026-11-07 连同可编辑职责删除。

补正后 `harken_studio` 与 `harken_studio_tests` 构建通过，64 项主题、设置、控件、表格和时间刻度相关测试通过。新增通用回归检查：已有不透明子控件在连续纯颜色预览和取消时收到重绘，保持布局、编辑内容、选区与原生样式不变。Dark / Light 的实际 Preferences 调色器、三种表格和 Dock 离屏核对共 166 项通过；直接读取窗口绘制缓冲区检查点击 OK 前的边界像素，没有调用强制重绘来掩盖刷新遗漏。较早的 112 项静态核对未覆盖这类连续预览问题，也沿用了错误的表格外框分类。此次核对未改写用户配色，不覆盖完整工程和原生输入。QSS 归属检查与 `git diff --check` 通过，记录和样张位于 `.temp/border-preview-fix/`。

Timeline clip 当前无描边，与轨道上下边缘各留 1px；标题使用独立背景的 title tab。主体和普通标题优先使用对象颜色，否则使用 `timeline.clip`；选中或拖动标题无对象颜色时使用 `timeline.clipSelected`，该职责同时保留名义范围背景的用途。标题先填充所在轨道的底色，再按状态叠加颜色，保留源 RGBA 的 Alpha；波形位于标题下方。普通 clip 按开始时间由早到晚绘制，同起点保留存储顺序；鼠标按相反顺序命中，拖动预览保持置顶。重叠标题仅在左端连续可见区域内对名称做右侧省略，左端被遮挡时不绘制名称，不向右侧空白段避让；Blend 保留原有名称避让。画布轨道分界与左侧标题区对齐，使用 `global.component.table.border`，不借用时间刻度的 `border.tick`。

Timeline 的 Entry 使用 `timeline.entry` 黄色、Exit 使用 `timeline.exit` 红色，播放与编辑 Cursor 使用 `music.cursor` 绿色；三者均由主题职责控制，画布不再局部覆盖 Cursor 颜色。Marker 位于刻度轴底部的 12px 区域，复用 Source 波形视图 trim 的双握槽手柄，Entry 向右、Exit 向左；悬停与选中按同一职责色加亮。

Timeline 不再显示遗留的 `EXT` 引用标记。clip 跨轨移动同步更新目标对象的树归属，多选保持相对轨道偏移；部分共用对象的 clip 换轨时，为迁移部分建立独立对象并共享原音频资源，其余 clip 留在原轨，整组换轨则迁移原对象。树归属、clip 数据和物理文件夹位置作为同一次撤销事务处理。

Track 与 Segment 的拖动、拉伸吸附对齐线统一使用现有 Track 样式：`accent` 按 160/255 系数保留源 Alpha，1px 实线、关闭抗锯齿。Segment 不再将吸附线画成 `status.success` 的 2px 绿色虚线；编辑游标和播放头继续使用各自原有绘制规则。

两种 Timeline 均取消 clip 的虚线预览轮廓，拖动和拉伸统一沿用 Segment 的选中态填充；移除 Track 专用的额外加亮状态。左侧区域的 Shift＋滚轮按 Segment 的轨道滚动路径处理，不再由 Track 的 dB 轴单独触发时间横移；画布和时间标尺上的 Shift＋滚轮仍横移。Track 的 dB 轴、振幅缩放与 Segment 的多轨管理保持各自用途。

表格列头使用次要文字；表格内部加粗的分组条目使用标题文字。蓝图对象名称使用常规字重和首要色，绘制、宽度测量与重命名输入框保持一致。蓝图底部栏目的文字，包括 Reset Layout 和缩放比例，使用首要色。Inspector 分类 Tab 的常态文字使用首要色，选中时保留强调色。面包屑当前项与可点击祖先项均使用次要色。

对象引用进入只读、关闭选择入口或整个控件禁用时，名称、图标、底色和边框都按原有颜色（主要、次要或错误色）叠上禁用遮罩，只读时仍可导航。可编辑状态下，继承引用保留次要文字，失效引用保留错误色。Inspector 中继承来的数值和对象引用不再保留主要前景，与其它禁用字段一致。平台标记的常态底色统一使用 `global.component.input.background`，不随所在控件变化。表单标记的边框按所在字段使用 Input、Button 或 Dropdown 边框；Source 的列头与语言分组标记及 Effect 的表格侧边标记的边线使用 Table.Border。当前平台有覆写时使用激活色填充，仅其他平台有覆写时使用标记色填充。表单字段不可用时，字段标记叠上禁用遮罩，与字段外框保持一致。不可编辑（例如继承）时仍可左键打开各平台取值对比窗，只是不提供右键改写覆写的菜单。`dimmed` 属性统一表示“不可用（只读压暗）”，由 `QtControlSkin::isUnavailable` 与启用状态一起判断；Filter 预览字段不再设置该属性，默认滤波仅以次要色曲线表示。分段控件进入数值编辑时使用主要文字，普通分段选项保持原有层次。

菜单栏标题悬停时使用 `interaction.hover`，展开后使用 `interaction.selected`。在弹出菜单和子菜单中，鼠标或方向键定位到的命令使用 `interaction.selected`。可用命令的文字、快捷键、勾选标记和子菜单箭头使用主要前景，禁用命令为主要前景叠上禁用遮罩。

同一颜色可能由 QSS、QPainter 或 QPalette 消费；绘制技术和所在面板都不构成新增颜色角色的理由。透明度、渐变与交互几何可以不同，颜色来源仍可共享。

## 解析与发布

`ThemeColorResolver` 接受当前主题的职责绑定与当前色卡值，将它们写入固定的渲染颜色位置。绑定的 `alpha` 表示 0 至 255 的透明度乘数，实际 Alpha 为职责颜色 Alpha × `alpha / 255`；省略时完整保留 RGBA。原有共享文字、网格、节点背景等派生关系已成为 Harken 的绑定声明，解析器不再为所有主题强制建立相同关系。

业务绘制与样式层同样保留源 RGBA，再乘透明度系数；最终 Alpha 为职责 Alpha × 绑定系数 × 业务系数。2026-10-31 的叠乘修正保留了既有系数，后续视觉取舍以各领域记录为准。波形在 Level 的 Quiet 和 Peak 之间插值时也保留源 Alpha。Dock 和样式颜色字符串传递完整 RGBA；SVG 的着色 Alpha 与图形自身透明度相乘，并保持栅格图像与导出的 SVG 一致。

2026-10-31 Alpha 修正后，`harken_studio` 与 `harken_studio_tests` 构建通过，56 项主题、资产、样式及相关测试通过，QSS 归属检查与 `git diff --check` 通过。本地对照图 `.temp/palette-alpha-review/palette-alpha-comparison.png` 使用当前保存的 Harken / Dark 配色，17 组实际组件及生产 Renderer 配合静态示例数据绘制，列出源职责 RGBA、现有业务系数与实际效果；未强制修改职责 Alpha，也未改写用户设置。图中包含收起与展开的 Meter、曲线、Timeline、Inspector、Dock、SVG、蓝图及音源范围等样本，不代表完整工程或所有动态状态的截图。渲染记录与测试结果同存于 `.temp/palette-alpha-review/`。

Harken 将 Qt 原生窗口、输入框、提示框和按钮背景绑定到对应表面职责，并同步原生文字与辅助颜色；色卡默认值、用户预览和取消恢复共用这些绑定。其他主题可以定义自己的对应关系。

主题发布与取消预览均向所有控件安排重绘。只更新顶层窗口会被 Qt 的不透明子控件优化截断；即使纯描边颜色变化没有改变 QPalette 或原生 QSS，已有子控件也必须重绘。调色仍复用原生样式与匹配缓存，无需重新安装样式或重建控件。

`HarkenStyle` 刷新控件调色板时，统一以当前主题快照生成的应用调色板为基础，再应用控件自己的样式声明。旧实现从控件已有调色板开始，部分颜色需要等待 Qt 后续传播，导致预览过程中生成的色块读取旧底色，而确认时读取新底色。预览、确认与取消共用这一发布路径。

输入占位提示通过 `qtPalette.placeholderText` 绑定到次要文字，样式层直接使用该绘制位置，不再从首要文字生成半透明颜色。

启动画面底部的项目名、进度百分比和状态文字统一使用首要文字，包括失败与取消状态；版本号使用次要文字。失败进度条仍使用错误色。

2026-10-31 文字职责调整后，`harken_studio` 与 `harken_studio_tests` 编译通过，58 项主题、设置、表格及蓝图控件合同测试通过。隔离设置下的 Dark / Light 高对比离屏渲染共 86 项检查通过，覆盖真实折叠标题、Explorer、设置分节、顶部项目名、表格内部的分组条目与普通列头，以及字段、禁用、输入框与下拉框占位提示；蓝图对象名称的首要色与常规字重、重命名输入框，以及同一下拉框从占位到选值再回空的颜色恢复也已核对，预览未改变已提交设置。该检查使用代表性组件，不代表完整工程与原生输入操作验收。记录位于 `.temp/text-role-review/followup/`。

`ThemeSnapshot` 中保留领域 Renderer 所需的已解析颜色槽位。主题职责可以绑定这些槽位，Renderer 只依赖自身样式，不需要读取任意主题职责名或全局主题管理器。快照发布后保持不可变，重新加载产生新快照。

主题包使用 `schemaVersion: 9`，同时支持版本 7 和 8。`entries.colors` 可指定颜色定义文件，文件声明 `roles`、`palettes` 和 `defaultPalette`；版本 9 起可选声明 `preview`，按顺序列出色卡下拉框色条展示的职责，每项为 `{"role": "<职责 key>", "weight": <1–100 的整数，缺省 1>}`，版本 7、8 出现该字段按未知字段拒绝加载。没有自带颜色定义的主题沿用基础主题的预览清单；自带颜色定义但未声明 `preview` 时，色条退回职责目录的前 10 项。每个职责提供 `key`、`description` 及 `bindings`；每个绑定提供有效绘制位置 `target`，可选 `alpha`。旧包的 `group` 和 `label` 仍可读取，界面从 key 推导分组表头和组内名称。每张色卡声明 `id`、`displayName`、`colorScheme` 与完整的职责颜色 `colors`。显式颜色定义替换继承的职责和色卡定义；未声明时继承基础主题。色卡 ID 仅在所属主题中有效。

主题加载校验角色、色卡和绘制目标的唯一性，检查职责引用、颜色值、Alpha 及色卡完整性。未知目标不会静默忽略。职责可使用主题自己的名称，但必须绑定到实际渲染位置。

声明 `entries.colors` 的继承层以该文档中的色卡值为准，同层 `tokens` 或 `visuals` 再赋值任何已绑定目标会报告冲突。未声明颜色定义的继承层可在 `tokens.colors` 直接填写已定义的 `global.*` 或 `local.*` 职责键，也可通过不带 Alpha 乘数的绘制目标更新所属职责，绑定顺序不改变语义；同层多个目标对同一职责给出不同颜色会报告冲突，给出相同颜色则允许。带 Alpha 乘数的目标不能直接反向覆盖职责值。未绑定的绘制位置可继续使用 `tokens` 或 `visuals` 中的字面颜色。

### 控件样式缓存与启动边界

`WidgetAppearance` 将目标控件匹配与祖先路径匹配分层缓存。规则先按控件类型筛选，再记录实际读取的名称、属性、类型和必要父链，包括导致不匹配的条件。祖先变化复用目标控件匹配结果，同一轮匹配每个属性只读取一次；全局规则与局部样式共享属性版本，局部样式作用域按当前父链查找。颜色声明变化复用既有匹配结果，选择器变化只清理对应样式的规则缓存。控件销毁立即清理缓存与观察连接，并使仍被引用的依赖失效。

`HarkenStyle` 负责调色板和几何更新，不将每次 `StyleChange` 当成整棵子树失效。输入观察器仅同步仍被缓存使用的属性，样式层消费变化结果，不重复扫描。真实结构变化引起的后代刷新在事件循环内合并，跳过被祖先覆盖的重复请求及尚未 polish 的控件；首次 polish、显示和样式读取补齐当前外观。Preferences 与业务面板的现有按需创建边界不变。

拥有独立样式表面的自定义 `QWidget` 面板须自行声明背景绘制职责。`ControlPanel` 显式启用样式背景，使面板底色在展开、重显及颜色预览后仍被绘制。它与其他无页签容器的面板一样直接使用面板底色，不另画顶部边框，Dock 当前页签与面板内容相接；共享样式层不因此扩大自动背景绘制范围。真实面板的像素与几何检查先复现缺失再验证修复，41 项相关测试在原生 Windows 与 offscreen 平台通过，默认主窗口与 #193 前的截图仍逐像素一致。

2026-10-30 启动对照使用 #193 合入前主线 `aaf1d2fe` 与基于 `25befb47` 的样式修复工作区：同机、同编译配置、隔离设置、原生 Windows，每次新进程创建空工程，预热后交替运行五次。main 入口到 Ready 的中位数分别为 966.389 / 1014.414 ms；主窗口结构为 119.142 / 140.861 ms，初始布局为 102.448 / 110.717 ms，工程界面恢复为 111.629 / 121.047 ms。历史时间用于差异审查，不作为必须完全一致的指标。完整启动的离屏路径在 Qt 的 `QWidget::render(QPicture)` 中异常，因此端到端验收采用原生平台，未修改该绘制路径。

40 项相关测试在原生 Windows 平台通过，128 组颜色预览渲染对照通过。通用回归测试覆盖缓存与重新解析结果的等价性，包括初始失配后来命中、复合条件短路恢复、原生祖先属性、替换选择器、换父级、局部样式、销毁及地址复用。绘制层恢复 Qt 自动背景范围，保留工具栏在原生样式包装下的补绘入口与原生文字对齐声明，并由尺寸握柄的样式规则接管其绘制。统一状态栏示例文字后，修复版与 #193 前的主窗口截图逐像素一致，677 个控件、115 个可见控件及全部控件几何一致。计时与视觉记录位于本地 `.temp/startup-before193-comparison/targeted-layered-*`、`normalized-verification-3/`；诊断位于 `.temp/startup-cache-detail-targeted/targeted.log`，颜色预览渲染位于 `.temp/theme-preview-profile/targeted-layered/`。

实际 MainWindow 的背景色、强调色各自确认/取消四组检查通过：1426 个控件、542 个跟踪控件、8 个模型保持不变，编辑绑定、预览中的已提交设置及最终持久值均符合预期，未触发模型重置或行增删。记录位于 `.temp/theme-preview-profile/targeted-layered-results.json`。

PR 集成复验基于已含 #194 的主线 `9235952a`：编辑器与测试目标重新构建，40 项原生测试、程序自检、四组实际窗口预览检查及完整截图对照再次通过。同条件五次交替启动的 #193 前 / 集成修复版中位数为 988.154 / 1063.991 ms；主窗口结构为 118.384 / 157.918 ms，初始布局为 103.162 / 112.914 ms，工程界面恢复为 112.420 / 119.011 ms。这组数据包含后续主线改动，与前一组样式修复独立对照分开记录。证据位于 `.temp/startup-before193-comparison/pr-*` 与 `.temp/theme-preview-profile/pr-main-results.json`。

## 用户颜色定制

内置目录将颜色职责分在 `global` 与 `local` 两个根下。每项包含完整职责键、用途说明和绘制绑定。外部主题可声明自己的目录，Appearance 按当前主题生成分类与颜色行。窗口壳层按钮细节和启动动画由各自的绘制器管理。

| 分类 | 数量 | 开放范围 |
|---|---|---|
| `global.foreground` | 4 | 标题、主要、次要、激活底色上的前景 |
| `global.background` | 11 | 主外壳顶栏和底栏、工作区、Dock 标题栏、面板、内容区、字段区、画布、浮层、分区和容器边界 |
| `global.component` | 19 | 依次为 Button.Background、Button.Border、Input.Background、Input.Border、Dropdown.Background、Dropdown.Border，随后是两级标题、网格、表格、滚动条、滑杆和选中背景 |
| `global.overlay` | 6 | 悬停、禁用、拖放叠色、高亮渐变的首尾两色和环境光 |
| `global.state` | 7 | 激活、标记、播放中、停止、成功、警告、错误 |
| `global.series` | 7 | 从 first 到 seventh 的分类色 |
| `local.toolbar` | 13 | 工具栏底色、控件底色、控件边框、上缘光带的首尾两色、播放、停止、复位、锁定试听、远程连接、数据采集、播放源 Original 与 Converted |
| `local.waveform` | 3 | `level.quiet`、`level.peak`、`trim` |
| `local.curve` | 3 | Volume、Pitch 和 Fade 曲线。Fade 用于音源波形的淡入淡出曲线及手柄，以及 Grid Editor 中 Selection → Transition 表内 Fade Out、Fade In 单元格的缩略线和点开后的编辑曲线。Mixing 中的曲线按条目使用分类色 |
| `local.meter` | 13 | 共用网格、Peak 的三个渐变色和保持线、Spectrum 的低频端和高频端渐变色及保持线、Spectrogram 的五个热力色阶 |
| `local.timeline` | 7 | 网格、轨道表头、轨道正文、Clip 底色、Entry 标记、Exit 标记、游标 |
| `local.blueprint` | 13 | 画布、节点标题与主体、端口停靠区、节点边线、端口背景与前景、节点选中渐变的首尾两色、网格、常态连线、选中连线和阴影 |

入口为可停靠的 **Preferences → Appearance** 面板。页签上方可选择 `Theme`、`Editor Scale` 与 `Information Language`。`Theme` 切换完整主题，包括字体、图标及控件尺寸。下方的 **Theme Configuration** 分组沿用 Inspector 的分类页签，在 **Colors**、**Typography** 和 **Spacing & Sizing** 之间切换。两个面板的分类页签在各种宽高下都横排在内容顶部。Colors 包含 Color Palette、分类与搜索、详细颜色表格及重置操作。切换主题时选中目标主题的默认色卡，Color Palette 仅列出该主题提供的色卡。字段沿用标准表单列比例；色卡选择不改变主题身份或非颜色属性。下拉框左侧显示色卡名称，右侧色条按主题声明的预览清单依次绘制职责颜色，各段宽度与清单中的权重成正比，色卡修改实时反映到色条。清单中当前主题不存在或重复的职责直接跳过；没有可用条目时取职责目录前 10 项等宽绘制。按比例换算后宽度不足 `spacingCompact` 的段，从清单末尾开始舍去，直到各段都达到该宽度。悬停提示逐行列出实际绘制的职责 key。Harken 内置清单共 15 项，权重合计 100：背景 55（Shell Header 5、Dock 8、Panel 22、Content 14、Canvas 6），控件 11（Button 7、Input 4），前景 12（Primary 7、Secondary 5），选中与强调 16（Selected 6、Activated 7、Marked 3），状态 6（Playing、Warning、Error 各 2）。

Colors 编辑当前主题的当前色卡。即使另一个主题使用相同色卡 ID，颜色修改也彼此隔离。表格按 key 的前两段分组，职责行显示其余各段组成的相对名称。分类筛选下拉框提供 `All categories` 和各个实际分组，如 `Global.Foreground` 和 `Local.Toolbar`。搜索可匹配完整 key 和用途说明，空组自动隐藏。列表并列展示当前颜色与 `Palette Default`，全局行与默认列展示色块和十六进制色值。局部当前值单元格右端提供独立的下拉箭头。普通色块宽 48 个逻辑像素，底部 4 个逻辑像素细条显示不透明度，外框沿用预览字段的组件边框，两列均随实时预览刷新。两列都是浮在行上的控件，选中行时呈现一致。细条按 Alpha 值显示不透明度：0 为空条，255 为满条；填充固定白色、背景固定黑色，不参与色卡管理。悬停在任一单元格可查看完整 key 和该颜色的用途。可编辑色块采用与 Filter 等预览字段相同的控件，悬停时边框变为激活色，单击打开 `ColorEditorDialog`；`Palette Default` 列的色块为只读，不响应悬停和点击。双击行或按 Enter 不再打开编辑器，与 Typography、Spacing & Sizing 的行内编辑方式一致。已自定义的职责名称按自定义值样式显示。上方是 SV 二维选色区域和窄 H 色相条，下方分别排列 H/S/V、R/G/B 数值，支持透明度的职责另显示 A 滑条与数值，使用公有 `LinearSliderPresenter`。标记色只编辑颜色，其表格色块下方的不透明度细条始终为满条。H 为 0–359，S/V 为 0–100，R/G/B/A 为 0–255，数值不显示单位后缀；A 独立于两种色彩坐标，修改透明度不重算 RGB。底部操作行左侧的 20×20 吸管图标用于屏幕拾色；拾色保留当前 A 值；拾色时按 Esc 取消此次拾取并恢复拾色前的颜色。

吸管右侧的 HEX 输入框与选色区域、通道数值和屏幕拾色同步。标记色接受六位 `#RRGGBB`。支持透明度的职责还接受八位 `#AARRGGBB`，前两位为透明度。输入或粘贴时均可省略 `#`。完整色值会实时预览，未写完或无效的输入在结束编辑时恢复为最近的有效色值。

Theme Configuration 初次打开时按当前页签的内容确定高度。拖动分组外框的底边可调整高度，悬停时底边高亮并显示上下调整光标。Colors、Typography 和 Spacing & Sizing 共用本次打开期间手动设置的高度，更改 Editor Scale 时按比例缩放。三个页签的表格都随可用空间伸缩。右侧常驻纵向滚动槽，内容超出表格可见高度时可在表内滚动。

Local 只能直接继承当前色卡声明的 `global.*` 职责。继承行在单行来源 key 前显示与来源菜单相同的只读方形色块，半透明色使用棋盘格底纹。列宽不足时在右侧显示省略号，悬停名称可查看完整 key。使用固定色或本地覆盖时，左侧显示可编辑色块和十六进制值。右端的独立箭头在两种模式下都能打开菜单。每个全局候选色均展示实际颜色与十六进制值，选源后立即采用其完整 RGBA。

继承行菜单首项为 `Override current color`，选择后即可以当前有效色开始本地编辑。分隔线下列出 Global 分组，当前来源及所属分组均带勾。固定色和本地覆盖行的菜单直接列出 Global 分组。选择任一 Global 即恢复继承。选色器确认后保存本地颜色，取消会恢复预览前的颜色。

`Reset Selected` 恢复色卡声明的来源和颜色。`Reset All` 清除当前主题当前色卡的所有自定义来源和颜色。旧设置中已保存的局部色值作为本地覆盖继续生效。

采用内置职责目录的主题会将旧的 `global.component.control.*` 色值迁移到 Input 和 Dropdown，对旧 Control 的继承改指向 Input。旧绘制键 `tool.stop` 和 `status.stop` 的配色迁入 `global.state.stop`，两者同时存在时沿用 `tool.stop`。

窗口环境光由覆盖在主窗口和每个浮动面板窗口最上层的光照层绘制，不接收鼠标。晕光取 `global.overlay.bloom`，是一团以窗口底边中点略下方为中心、按窗口宽高拉伸的椭圆径向光，半径为宽高的 90%，从底部向上淡出，窗口上部约 18% 不着色。各表面保持自己的不透明颜色，光照层在最上方叠加：强度由该职责的 Alpha 决定；Dark 用滤色混合，Light 用正片叠底。只有用画布底色绘制的区域保持中性：图表绘制在填充画布底色的同时登记绘图区（曲线、滤波器响应、混音行、Meter），波形视图登记其绘图区，蓝图和时间线画布整块中性，外观设置中的颜色色块也保持中性。图表周围以 `global.component.table.background.shell` 绘制的标尺与边距、时间线标尺和轨道表头与表格一样受光照。菜单、下拉列表和提示框是独立弹出窗口，不受光照层影响。

Light 使用上表的默认引用关系。Dark 中 `local.toolbar.background`、`local.toolbar.control.background`、`local.toolbar.control.border`、`local.timeline.track.background.header`、`local.timeline.track.background.body`、`local.meter.peak.gradient.normal`、`local.blueprint.node.border`、`local.blueprint.grid` 和 `local.blueprint.connection.selected` 默认使用专色，其余沿用默认引用。其余局部职责沿用各自的色卡专色，同样可以手动选源。`local.curve.volume` 使用色卡专色，Dark 为 `#33B6E5`，Light 为琥珀色 `#915A18`。

Harken 内置 Dark 和 Light 两张色卡，默认选用 Dark。Dark 使用 Banner 的近黑底、白字和四种强调色。青 `#33B6E5` 用于激活与焦点，蓝图端口沿用对激活色的继承。青绿 `#22B497` 用于 Peak 底段、第一条绑定曲线和波形，绿 `#3DBA4E` 用于成功、播放和音高衰减，蓝 `#2A7FD4` 用于无对象色的时间线片段和裁切手柄。Loop 等分段开关的当前项用 `global.component.selected`，与列表和菜单的选中态共用。输入槽比表单底板深，按钮和下拉框底色同为 `#34373C`。

Dark 加强面板和输入槽的明暗层级。高亮渐变从绿 `#E63DBA4E` 到蓝 `#E62A7FD4`，主工具栏上缘光带和实时频谱随之呈现绿到蓝的过渡。滑杆填充从绿 `#3DBA4E` 渐变到蓝 `#2A7FD4`。环境光为 `#003393E5`，Alpha 为 0。时间线 Entry 标记为 `#C9AF45`。

| 局部职责 | 默认继承源 |
|---|---|
| `local.toolbar.background` | `global.background.panel` |
| `local.toolbar.control.background` | `global.component.button.background` |
| `local.toolbar.control.border` | `global.component.button.border` |
| `local.toolbar.overline.first`、`local.meter.spectrum.gradient.low`、`local.blueprint.node.selected.gradient.first` | `global.overlay.highlight.first` |
| `local.toolbar.overline.second`、`local.meter.spectrum.gradient.high`、`local.blueprint.node.selected.gradient.second` | `global.overlay.highlight.second` |
| `local.toolbar.play`、`local.timeline.cursor`、`local.curve.playhead` | `global.state.playing` |
| `local.toolbar.stop` | `global.state.stop` |
| `local.toolbar.lockAudition` | `global.state.activated` |
| `local.meter.grid` | `global.component.grid` |
| `local.meter.crosshair` | `global.component.crosshair` |
| `local.meter.peak.gradient.normal` | `global.state.activated` |
| `local.meter.peak.gradient.warning` | `global.state.warning` |
| `local.meter.peak.gradient.overload` | `global.state.error` |
| `local.blueprint.canvas.background`、`local.timeline.track.background.body` | `global.background.container.canvas` |
| `local.timeline.track.background.header` | `global.background.container.fields` |
| `local.blueprint.node.border` | `global.background.border.zone` |
| `local.blueprint.node.port.background` | `global.state.activated` |
| `local.blueprint.node.port.foreground` | `global.foreground.opposite` |
| `local.blueprint.grid` | `global.component.grid` |
| `local.blueprint.connection.selected` | `global.component.selected` |

Blueprint 缩小为简约节点时，使用 `local.blueprint.node.header.background` 填充整个节点。标题和主体在 Dark 下分别默认使用 `#24262A` 和 `#15171A`，在 Light 下分别使用 `#DCE4EC` 和 `#E8EDF3`。常态与悬停共用 `local.blueprint.node.border`。播放描边沿同一节点边界绘制，使用播放态的线宽。选中节点沿边缘画一条细亮线，覆盖在节点边线上，与节点边线同宽，常规视图下为 1 个逻辑像素。亮线从左下角向上和向右两个方向沿边缘延伸，各约 2/5 周长，合计约 4/5，未亮的一段落在右上角附近。左下角最亮，使用 `local.blueprint.node.selected.gradient.first`；沿边缘在前 80% 的延伸内过渡到 `local.blueprint.node.selected.gradient.second`；前 65% 保持满亮度，之后平滑淡出到透明，淡出处露出节点原有边线。颜色按周长均匀分布。亮线外侧有两层淡光晕，分别按 12% 和 20% 的 Alpha 比例叠乘，宽度不超过选中区。选中连线使用 `local.blueprint.connection.selected`。连线经过外圈描边时保持可见。试听目标在蓝图节点标题右侧显示使用主要前景色的耳朵图标，简约节点同样显示。点击耳朵可锁定或解锁试听目标，锁定时耳朵背景使用 `local.toolbar.lockAudition`，图标使用 `global.foreground.opposite`。耳朵按钮沿用图标按钮的紧凑圆角和悬停叠色。标题文字和对象图标保留各自的正常前景或媒体诊断色。

节点仅在有端口的一侧向外延伸 12 个逻辑像素作为停靠区。停靠区使用 `local.blueprint.node.shell.background`，Dark 为 `#17191D`，Light 为 `#C8D3E1`。节点描边沿主体边界绘制。端口沿原行或列放到停靠区外缘，连线端点和命中区随端口移动。

端口轮廓和折叠、展开控件的底色使用 `local.blueprint.node.port.background`，折叠、展开符号使用 `local.blueprint.node.port.foreground`。插口内的线头沿用连线颜色，随播放和选中状态更新。线头周围的空隙透出停靠区或画布。旧的 `local.blueprint.node.port` 和 `local.blueprint.port.audio` 自定义迁入端口背景。连线常态使用 `local.blueprint.connection`，Dark 为 `#6A7076`，Light 为 `#74859A`。原 `local.blueprint.connection.containment` 自定义迁入 Connection。节点和连线标签文字共用 `local.blueprint.shadow`。

使用内置职责目录的色卡会把旧 `local.blueprint.grid.dot` 的配色或继承来源迁到 `local.blueprint.grid`。旧 Control、Value 端口色、Placement、Organization 连线色和节点波形色随主题加载清理。蓝图节点与 Source 波形视图共用波形绘制器。旧 `nodeGraph.node.borderNormal` 和 `nodeGraph.node.waveformCenter` 加载时清理。

同一字段的变量绑定按绑定顺序依次使用 `global.series.first` 至 `global.series.seventh`，超过七条后从第一色循环。Inspector 的曲线缩略图和曲线编辑器按同一顺序取色。

采用内置职责目录的主题在升级时清理旧时间线、波形、仪表与曲线的局部 Shell、Canvas、边框和标尺覆盖。已有全局 Shell、Canvas 和表格边框配置决定这些区域的颜色。旧的时间线和波形局部网格颜色及继承来源在升级时清理，两者直接使用已配置的全局 Grid。独立主题包可继续显式绑定其绘制目标。

File Viewer 音频预览、音源裁切视图和 Blueprint 节点波形使用 `local.waveform.level.quiet` 与 `local.waveform.level.peak` 按振幅着色。Blueprint 节点波形和 Inspector 的 Sources 波形预览共用 `global.component.input.background` 底色。旧 `nodeGraph.node.waveformBg` 和 `waveform.rawPeaks.background` 随主题加载清理。`local.waveform.trim` 控制裁切标记，`local.curve.fade` 控制淡入、淡出曲线与端点。选中端点和拖动中的贝塞尔手柄使用同一 Fade 色填充，Dark 默认为 `#22B497`，Light 为 `#278250`。内置目录的旧 Static、Ruler 和 Trim 职责随改名迁移颜色与继承来源。旧 Loop 和 Multiband 的定制在升级时删除。 旧 `local.waveform.fade` 与 `local.curve.grid.fade` 的颜色或继承来源迁入 `local.curve.fade`，已设的新键优先，其次采用旧波形配置。

主题包在色卡的 `colors` 中用 `"local.toolbar.play": {"source": "global.state.playing"}` 声明引用。继承该主题的子包可在 `tokens.colors` 中使用相同写法重新指定来源，或者写入十六进制色值，使该职责成为子包的固定默认色。引用的目标必须是当前主题声明的 Global 颜色职责。

选色器的 SV 二维颜色区域与 H 色相条都是输入控件，两者外框统一使用输入边框 `input.border`，每次绘制读取当前主题颜色，并随主题统一发布实时重绘。

主题选择、色卡选择、完成颜色编辑、恢复默认及 Information Language 均即时保存。切换主题选择目标主题的默认色卡，重新加载主题和程序重启则保留已保存的主题与所选色卡。颜色对话框实时预览编辑结果。OK 保存当前颜色，Cancel、Esc 或关闭选色器恢复已提交外观。关闭或停靠 Preferences 不撤销已保存设置；AI 连接配置仍使用独立的 Save Connection 事务。

升级使用内置职责目录的色卡时，已保存的旧职责值迁入相应的完整 key，显式新值优先。原 `content.background` 同时迁入 `global.background.container.content` 和 `global.background.container.fields`，`border.layout` 同时迁入面板与分区边框。版本 7 内置职责目录里的 `global.background.border.zone` 改名为 `global.background.border.panel`，原 `global.background.border.container` 改名为 `global.background.border.zone`。已保存的颜色和继承来源随其职责迁移。旧的独立分段开关色已退役。旧表头、标尺和轨道的覆盖随对应职责迁移。旧 `local.tools` 动作的颜色与继承来源迁入 `local.toolbar`，原基础轨道色迁入轨道正文。旧交替轨道色的值与继承设置在升级时移除。

更早一代的职责键在主题包和已保存设置中按同一张表迁移：`accent.primary` 迁入 `global.state.activated`，`accent.text` 迁入 `global.foreground.opposite`，`background.hoverOverlay`、`background.selected`、`background.dropTarget` 分别迁入 `global.overlay.hover`、`global.component.selected`、`global.overlay.drop`；`background.primary` 迁入内容区与画布底色，`background.secondary` 迁入 Input、Dropdown 底色与浮层底色，`background.tertiary` 迁入按钮底色、Blueprint 节点主体与滑杆底轨；`border.primary` 迁入面板与分区边框，`border.secondary` 迁入按钮、Input、Dropdown 与表格边框；Curve 的 `curve.lassoFill` 迁入 `global.overlay.lasso`。自带颜色定义的主题包中，旧 token 迁入首个对应职责的绘制位置，指向旧键的绑定展开为全部对应职责的绘制位置。`tool.all`、`curve.ghost`、`curve.lassoBorder`、`curve.crosshairContrast` 及 Spectrum 的 fill、glow、`lineHighlight` 颜色键已退役，加载时直接忽略。

主题选择保存在 `Appearance/ThemeId`，色卡选择保存在 `Appearance/PaletteId`。颜色覆盖以主题 ID、色卡 ID、职责键分层保存在 `Appearance/ThemePaletteColors`，不修改主题包或项目。旧设置在读取时迁移到所属主题的默认色卡；测试 Amber 不再作为可选配色保留。暂不可用主题的旧默认覆盖以空色卡键暂存，主题恢复后再迁入其声明的默认色卡；已有明确色卡覆盖优先。活动职责失效导致恢复失败时，仍保留其他主题与色卡的覆盖，避免随后保存时丢失。

Harken 已保存的 `text.muted` 覆盖迁入同一色卡的 `global.foreground.secondary`；已有 `global.foreground.secondary` 覆盖优先，并移除旧职责键。该迁移作用于使用内置职责目录的主题，自定义目录的同名职责仍按原键读取。

读取当前及旧版存储格式时跳过无法解析的色值，保留所有有效覆盖，包括未安装主题的私有职责。损坏的存储值不阻断后续切换、预览或保存；新提交的非法颜色仍被拒绝。

组合时先取主题与色卡的基础快照，再应用当前主题的字体和尺寸覆盖，并从基础尺寸推导组件尺寸。颜色覆盖按当前主题和色卡读取，解析职责绑定后再按 Editor Scale 发布快照。颜色覆盖与主题包共用 `applyThemeColor` 的绘制位置赋值路径。预览取消使用已提交候选，未知角色、非法颜色、存储不可写或跨线程发布均不提交新设置。

连续预览同一主题和色板时复用首次加载的基础候选与色板，每次都从未应用用户覆盖的颜色生成结果，避免反复扫描主题清单及解析继承链，也避免移除覆盖后残留上一次预览的颜色。取消、成功提交、成功切换或重新加载主题后结束该缓存的生命周期；提交和显式重新加载继续读取基础主题和色板。

选色器立即更新自身颜色，Appearance 页面在连续输入期间以 16 ms 周期合并输入，只发布最新颜色；没有待发值时停止定时器。已有定时器不因新输入反复延后，也不在每次绘制完成后重新等待完整周期。确认直接保存选色器的最后值，不依赖待发定时器；取消、隐藏、销毁或外部提交会清除待发输入，避免结束编辑后重新出现预览。颜色表的预览、确认与取消共用完整刷新：更新所有行的当前值与默认值色块、色卡缩略图及关联展示。移除预览只更新当前行的分支，避免边框和透明棋盘底色变化时漏掉其他色块。

2026-11-01 的一致性修复后，`harken_studio` 与 `harken_studio_tests` 构建通过，65 项主题、设置、控件、表格和时间刻度相关测试通过。通用回归逐一编辑 Dark / Light 的全部 72 项职责，核对预览与确认的完整主题快照、所有当前/默认色块和色卡缩略图一致，以及重复预览、取消恢复和预览不持久化。参数 Slider 的六种方向/样式/禁用组合另有 36 项窗口绘制缓冲区检查通过，覆盖两张色卡下的 border 独立性、轨道颜色、预览/确认一致和取消恢复。检查使用隔离设置与 offscreen 平台，不代表完整工程和原生输入验收；记录分别位于 `.temp/theme-preview-contract/` 与 `.temp/parameter-slider-review/`。

每次外观发布都发送 `appearanceChanged`；`themeChanged` 只用于主题、资源及非颜色结构变化。字体按实际排版值比较，纯色发布不发送 `fontChanged`。颜色消费者更新绘图、图标或失效缓存，保留树模型、参数 presenter、组件布局和正在进行的编辑。Blueprint 将 Qt `PaletteChange` 与外观通知合并为绘图缓存刷新，保留隐藏的节点编辑器；渲染器内数值未变时复用尺寸，增益节点列宽仅在渲染编辑器创建时测量，颜色变化重新记录绘图。数据变化仍更新值与尺寸，字体、样式及完整主题变化仍走结构刷新并重新测量。资源版本与快照版本分离，同一套资源跨调色快照复用；显式重新加载主题仍更新资源版本，旧快照的资源句柄保持有效。相同应用调色板、字体和 QSS 不重复安装，不再全局清空 QPixmapCache。

`QtControlSkin` 和 `QtAdsThemeAdapter` 的既有声明继续提供唯一的样式来源。`WidgetAppearance` 将颜色、边框、圆角和资源等绘制属性交给 `HarkenStyle` 在绘制时读取，仅把字体与布局所需声明安装为稳定的 Qt 样式表；Qt 会绕过代理绘制的少数子控件几何和字体也由相同声明提供。选择器按类型、对象名、属性、祖先关系、状态、特异性和源顺序匹配，局部 QSS 保留层级优先级。折叠面板的标题、指示线和层级竖线复用同一解析器托管局部声明，调色时不重装局部 QSS，字体、间距、展开状态和自定义指示色保持原有来源。颜色更新只解析变化的声明块并复用控件匹配缓存，类型、属性、层级或样式变更时才使相关缓存失效。全部使用 Qt 公开 API，不依赖 Qt 私有样式缓存。该调整不改变主题包合同：完整主题仍可替换字体、尺寸、组件布局和资源，色板继续只覆盖主题的颜色。

菜单和工具栏迁移复审发现，Qt 样式表包装层会接管部分绘制入口，并把菜单栏项目矩形缩至内容区域；原迁移遗漏这些分工，造成表面和边框缺失、高亮未覆盖留白、透明底色重复叠画以及下拉按钮状态错误。现由 `PE_Widget` 绘制菜单栏与工具栏表面，菜单栏状态背景恢复声明的 padding 和 border，文字和图标沿用 Qt 公开绘制入口；浮动工具栏在原生背景填充后补画声明边框，分隔符和三种工具按钮 popup 模式分别遵守其绘制入口。圆角栅格和半透明直角边框叠画顺序也按原 QSS 行为恢复。修复继续读取同一主题声明，没有恢复调色期间的全局 QSS 重装。

通用表单复审还确认四类实际形状回退：进度内容盖住外边框、下拉框箭头被横向压窄、窄滚动条的超限圆角变成胶囊，以及标签页面板的方角被错误圆角化。进度内容区域现保留声明的 margin、border 和 padding，填充长度沿用 Qt 截断规则；下拉箭头沿用声明的子控件尺寸并保持图片比例。半径使用横、纵两个分量，`border-radius` 按 Qt QSS 的一至两个值解析后应用四角，不按 CSS 的四角缩写展开；相邻半径超过边长时也沿用 Qt 的归零规则。单角声明和不等宽边框保留对应的横、纵半径。

下拉框的盒模型、尺寸提示、编辑区、箭头区和鼠标命中统一由 `HarkenStyle` 按声明计算，避免 Qt 包装层继续采用默认 16px 区域而与原 20px 箭头错位。`WidgetAppearance` 只在声明几何变化时应用尺寸约束并刷新布局，纯调色保留业务代码随后设置的固定尺寸和当前选项。原生 QSS 继续提供字体及其他非盒模型声明。Slider 填充区分界沿用 Qt 对偶数尺寸 handle 的中心计算，半透明颜色不再暴露一像素错位。所有实线边框共用逐边直条、梯形和半角弧段，保留不等宽、不同色边框交接处的原栅格覆盖。

2026-10-30 的隔离性能探针使用 Windows、Qt 6.8.3、RelWithDebInfo、offscreen、HarkenStyle/Fusion，每组 3 次预热与 27 次采样。300 个普通按钮/输入/下拉/标签共创建 826 个 QWidget，背景色和强调色的发布加事件处理 p50 分别从 92.84 / 92.01 ms 降为 9.59 / 12.17 ms；同时打开 Appearance 和选色器共 932 个 QWidget 时，从 118.72 / 119.26 ms 降为 13.43 / 14.87 ms。连续每 8 ms 输入颜色、持续 2 秒的 932 控件场景，两种颜色均发布 124 次，约 62 Hz，输入同步处理约 0.04 ms。

最终实际 MainWindow 探针使用隔离临时工程，包含 Segment、Track、Sound、Timeline、Inspector、Explorer、Blueprint、Preferences 和选色器；窗口为 1600×1000，共 1426 个 QWidget。外观修复后的背景色确认/取消场景分别发布 42.95 / 43.65 次每秒，强调色分别为 37.04 / 37.58 次每秒，输入同步处理 p50 为 0.061–0.064 ms。修复前对应记录为背景色 53.53 / 51.14、强调色 40.53 / 42.06 次每秒；本轮复测较低，后续性能评估应以外观正确的最终版本为准，当前数据未单独量化各项修复的成本。强调色每帧局部 QSS 重装已消除，连续 2 秒的 StyleChange 从 438–450 次降至 3 次，剩余为三个隐藏折叠标题各一次；FontChange 仅剩这些标题各两次，Blueprint 临时测量标签的字体事件已消除。跟踪的 542 个控件、4 个隐藏节点编辑器及 8 个模型均保持，模型 reset 和行增删为零。预览不写入设置；停手后最后颜色正确、快照稳定、无重复发布且定时器停止；确认和取消后的快照与持久值均符合预期。这些数字为 Qt offscreen 事件循环的预览发布频率，不等同于显示器帧率，也不能据此承诺所有工程达到 60 fps。剩余成本涉及调色板传播、绘图缓存更新与窗口绘制。

上一轮渲染探针没有真正覆盖 `QMenuBar` 和 `QToolBar`，当时的菜单对照结论不能外推到菜单栏、工具栏及其完整交互状态。本轮以 `d9b21986` 的原 `HarkenStyle` 和未改动的 QSS 声明冻结基准，固定 Fusion、96 DPI、DPR 1，Windows/offscreen 与默认/半透明四种组合共 248 张菜单和停靠工具栏图像全部逐像素一致，控件及菜单项几何一致。范围包含图标、禁用、快捷键、勾选、子菜单、分隔符、普通及语义工具按钮和三种 popup 模式；浮动工具栏另由表面与边框契约测试覆盖。已通过 Windows 原生鼠标键盘操作核对隔离 MainWindow 的 File、Edit、View、Editors 菜单、子菜单、Windows 工具栏下拉和 ALL 按钮；多屏 DPI 未覆盖。

通用表单的 136 个预览组合全部满足预览与完整应用一致、取消恢复原图，并保留焦点、选区、可见性和控件几何。与冻结旧 QSS 的 32 组对照中，菜单与下拉弹层逐像素一致；表单每张仅剩 Tab 底部 5 个接点，ARGB 最大通道差 2，来自零圆角背景路径的栅格覆盖，不涉及轮廓、内容区域或控件尺寸缺失。表头字体的显式属性标记序列不同，字体指标与实际文字渲染一致。不将这些结果表述为整个软件逐像素完全一致。

下拉框另有独立尺寸与点击范围对照：真实生产样式和表单 24/24 组、经受管入口安装显式 min/max 声明的 4/4 组均与旧 QSS 一致，覆盖 LTR/RTL、可编辑/不可编辑、尺寸提示、硬约束、frame/edit/arrow、实际 lineEdit 和逐位置 hitTest。直接调用 `setStyleSheet` 安装未受管下拉框盒模型的 4 个人工场景仍会由 Qt 接管几何并采用默认箭头宽度，保留为接口边界，未更改预期掩盖差异；仓库没有这一生产调用路径，盒模型扩展须经主题或受管样式入口。

性能及渲染原始数据位于本地 `.temp/theme-preview-profile/`，最终实际窗口使用 `main-window-visual-fix7-` 前缀，菜单工具栏汇总为 `menu-toolbar-fix7-summary.json`，通用表单为 `render-menu-toolbar-fix7*`。下拉框尺寸与命中范围记录位于 `.temp/combo-size-contract/fix6-size-contract-summary.json`；fix7 仅调整共享边框绘制，没有改变该几何实现。

上一轮预览性能与绘制修复的 `harken_studio` 和 `harken_studio_tests` 编译通过，相关 78 项测试、QSS 归属检查及其 6 项脚本测试通过，Studio `--self-test` 返回 `ok: true`。这些历史记录覆盖全部可编辑颜色不触发结构/字体重建、完整主题仍应用字体与结构、资源缓存跨配色快照复用、局部样式层级、编辑状态保持，以及预览停手、确认和取消的生命周期；不作为本次主题色卡合同变更的验收结果。

实现入口为 `ColorPalette.*`、`BuiltinTheme.*`、`ThemeColorCatalog.*`、`ThemeColorResolver.*`、`ThemeManager.*`、`ThemePackageParser.*`、`ThemePackageLoader.*`、`Dialogs/ColorEditorDialog.*` 和 `Dialogs/Settings/Pages/AppearancePage.*`。主题色卡契约覆盖不同职责目录、同名色卡跨主题隔离、主题切换默认色卡、非颜色属性保持、预览取消、重置、重载、重启及旧设置迁移。

本次主题色卡模型在 Windows x64、Qt 6.8.3、RelWithDebInfo 下完成 `harken_studio` 与 `harken_studio_tests` 构建，相关 65 项测试通过，QSS 归属检查及其 6 项脚本测试通过，Studio `--self-test` 返回 `ok: true`。隔离设置的真实 Qt 验收窗口检查了 Dark / Light 切换、颜色编辑器、复选框和 Light 启动画面；未覆盖所有业务面板或实际多屏 DPI。新增浅色验收发现的勾号固定白色与栅格着色缩半问题已修复，通用测试验证启用／禁用勾号可见性及 1x／2x 着色后的像素覆盖和 DPR 保持。记录位于 `.temp/theme-palettes-final-tests.xml` 与 `.temp/theme-palette-validation/`。

以下为全局色板模型调整前的历史验收记录，不代表当前模型的验收结果。

颜色定制的实际窗口验收复用完整 Studio 与隔离用户设置。历史对话框阶段的截图与响应记录位于本地 `.temp/color-customization-qa/`，不作为同步可停靠面板后即时保存行为的验收依据；不覆盖操作系统原生输入链路与多屏 DPI。

当前主干基线为 `049e8af`。Windows x64、Qt 6.11.0、`windows-ninja-clang-dev` / `RelWithDebInfo` 下的 `harken_studio` 与 `harken_studio_ci_tests` 构建通过。Studio PR 分组检查共 136 组，352 项通过，1 项符号链接环境测试跳过，无失败或未运行项；记录位于本地 `.temp/studio-color-review-tests/`。新增契约覆盖连续预览的基础候选隔离、移除覆盖以及取消、提交、主题切换和重新加载时的缓存生命周期。QSS 归属检查及其 6 项脚本测试、帮助 JSON 和差异检查通过。

实际可停靠 Preferences 已核对两套十色色板、即时 HEX 保存、无效输入拦截、预设覆盖隔离、三种 Reset、选色器预览/取消/确认，以及切页和真实 dock 关闭重开。关闭时只取消仍打开的选色器预览，已提交配色保留。800×550 与 640×480 浮动窗口的色板及滚动区域可用；800×550 滚动到底部后可完整操作颜色编辑与 Reset。当前截图使用 `immediate-` 前缀，行为记录为 `.temp/color-customization-qa/immediate-qa-report.json`；均为隔离设置下的实际 Qt 控件渲染，不覆盖原生鼠标键盘链路和多屏 DPI。

## 已收束的 UI 配置

| 已移除的键 | 共同来源 |
|---|---|
| `border.accent`、`slider.fill`、`knob.arc` | `state.activated` |
| `panel.border` | `border.layout` |
| `knob.face`、`shell.buttonPressed` | `popup.background` |
| `shell.menuHover` | `interaction.hover` |
| `shell.buttonHover` | `interaction.hover` |
| `shell.menuPressed` | `interaction.selected` |
| `shell.menuPressedText` | `text.primary` |

以上 10 个 UI 字段连同独立配置键均已删除，保留的消费者直接使用共同来源。表中的旋钮绑定是历史收束记录，旋钮实现与剩余的指示线职责已在 2026-11-01 清理。窗口关闭按钮、标题栏文字等仍保留其视觉职责。

## 主题参数收束（2026-11-07）

**颜色。** `ThemeColors` 不再保留同义槽位：`textMuted` 并入 `text.secondary`，`viewBorder` 与 `sectionSeparator` 并入 `border.layout`，菜单栏文字并入首要文字，窗口按钮文字使用次要文字、悬停使用首要文字，关闭按钮悬停底色使用错误色；Control Panel 背景使用 `panel.background`，播放与停止图标使用各自的 Tools 分组颜色，拖放目标在 2026-11-08 改由独立的 `interaction.dropTarget` 职责承担（见上文职责表）。Qt-ADS 的关闭按钮色复用窗口关闭按钮色，未激活标签文字使用次要文字；Dock 背板 `qtAds.chromeBackground` 绑定 `workspace.background`。`bus.background`、`timeline.clipBorder`、`timeline.clipSelectedBorder` 没有绘制消费者，连同可编辑职责一起删除，已保存的覆盖在恢复设置时移除。

无消费者的渲染槽位一并删除：Scene3D、Spatial、Monitor、Feedback 整组，Meter 的基础色、Stereo、Layout、示波器色、clipBackground 与 Spectrogram timeText，Waveform 的 line / fill / cursor / regionMarker / selectionHighlight，Music 的 trackColors / loopRegion，以及若干节点、蓝图与 Timeline 的未用色。时间序列图的多条曲线改用分类色板区分。主题包中这些键，以及同义别名 `curve.line`、`meter.peakMeter.gradientGreen`、`meter.peakMeter.gradientGreenStop`，均按未知键拒绝。

**状态层。** 普通交互表面的悬浮叠加由 `interaction.hover` 单独配置 RGB 和 Alpha。Dark 默认 `#1BF2F4F5`，Light 默认 `#14202B38`，格式为 `#AARRGGBB`。带状态含义的颜色通过 `ThemeColors::stateColor` 向首要文字色混合 8%（悬停）、12%（按下）、16%（强调），保留源 Alpha。画布图形标记（Timeline marker、编辑游标、Source 波形视图手柄）的悬停与选中使用 `Highlight`，按首要文字相对底色的明暗方向调亮或调暗 35%。未选中的 Mixing 曲线使用源 Alpha 的 50%。QSS 的柔和底色统一使用 `ThemeSoftTintAlpha`（36 / 255）。

**QSS 令牌。** 颜色令牌与 QSS 一一对应，删除了没有使用者的令牌，工具栏状态按钮使用各自的 Tools 分组颜色及其悬停状态；尺寸令牌随布局收束合并为 `@iconExtent@`、`@smallIconExtent@` 等档位名称。未匹配任何控件的 `.TrackHeader`、`.ClipBlock`、`.NodeHeader`、`.NodeBody` 规则已删除。

2026-11-07 在 Windows、Qt 6.11.0、`build-nc` RelWithDebInfo 下，`harken_studio` 与 `harken_studio_tests` 构建通过；主题、样式、颜色、设置、表格、Timeline、Meter、曲线、蓝图、Inspector、缩放与字体相关的 231 项测试中 230 项通过、1 项符号链接用例跳过。完整编辑器测试 687 项中 684 项通过、1 项跳过，2 项失败：`EditorDockLayoutTest.ColorRefreshPreservesBlueprintEditorsAndStructureRefreshReplacesThem` 单独运行通过，属于前文记录的跨套件隔离问题；`EditorProjectPackExporterManifest.PartialPublicationCombinesScheduleAndEffectCapacity` 在运行时 `ActivateCanonicalMembersV1` 返回 -415，位于 Pack 导出与引擎激活路径，本次未改动相关代码。QSS 归属检查及其 6 项脚本测试通过，`--self-test` 返回 `ok: true`。2026-11-08 的布局职责收束使用离屏真实窗口探针，在 Dark / Light 下截取主窗口、Explorer、Inspector、Preferences、Project Settings、Log、Information、Blueprint 与 Timeline（Segment / Track），并导出各面板边距、控件高度与行高；与 main 基线对照确认 Explorer 搜索栏上边距、分区标题、行高与表格行高的统一，以及 Inspector Playback 分节在离屏截图中需等待展开动画结束才显示内容（main 同样存在）。

Timeline 与 Source 波形视图的时间轴刻度共用 `timeAxisTickColor`：主刻度共用 `global.component.grid` 的完整 Alpha，次刻度源 Alpha 乘 50%。次刻度取主刻度长度的一半，按最近的整数像素取整，默认主、次刻度分别为 12 px 和 6 px。Segment 的时间尺将刻度画到下边框，Marker 手柄叠在同一行。Clip 取消顶部 1px 留白，只保留底部给轨道分隔线的 1px（`clipBottomInset`）。Segment 视图的轨道头列与时间轴之间留出与面板内分割条相同宽度（`control.splitterExtent`，4）的缝隙，底色 `@contentBackground@`，两侧各一条首要边界线；整条缝隙都可拖动调节：轨道区由调节条绘制并接收鼠标；标尺段由标尺在 cursor 手柄之前绘制缝隙，上方覆盖透明命中层，落在 cursor 手柄上的按下与拖动原样交给标尺，其余位置进入宽度调节；悬停与拖动时整条缝隙显示强调色。蓝图节点紧凑 Slider 恢复 `cb8e8359` 之前的槽高 6、滑块宽 5。

## Harken 的领域绑定

下表记录 Harken 的领域绘制位置与角色绑定。其他主题可以为这些位置声明不同的来源。未写透明度时保留源颜色；表中的 Alpha 数值均表示乘数的分子，实际系数为该值 / 255，不覆盖源颜色的 Alpha。

| 曲线与波形绘制位置 | Harken 来源 |
|---|---|
| `curve.canvasBackground` | `content.background` |
| `curve.canvasBorder` | `global.component.table.border` |
| `curve.plotBackground` | `content.background` |
| `curve.handleFill` | `input.background` |
| `curve.grid` | `global.component.grid`，Alpha 100 |
| `waveform.dbScale.grid` | `global.component.grid`，Alpha 100 |
| `curve.plotBorder` | `global.component.table.border` |
| `waveform.splitStereo.divider` | `global.component.table.border` |
| `music.beatGridMajor`、`music.beatGridMinor` | `global.component.grid`，Alpha 分别为 48、18 |
| `curve.axisText`、`curve.handleBorder`、`waveform.dbScale.label`、`waveform.splitStereo.label` | `text.secondary` |
| `curve.handleLine` | `text.secondary`，Alpha 110 |
| `curve.handleActiveBorder`、`curve.handleActiveFill`、`curve.pointBorder`、`curve.pointSelectedFill` | `state.activated` |
| `curve.pointSelectedBorder`、`curve.readoutText` | `text.primary` |
| `curve.crosshair` | `global.component.crosshair`。曲线、波形视图使用这一项；电平表使用默认继承它的 `local.meter.crosshair` |
| `curve.playhead` | `local.curve.playhead`，默认继承 `global.state.playing` |
| 框选 | `global.overlay.lasso`。虚线边保留职责 Alpha，填充按 48/255 叠乘，线宽 1px |
| `curve.readoutBackground` | `popup.background` |
| `waveform.previewPlayhead` | `status.play`；Timeline 播放游标 `music.cursor` 的默认值取同一颜色，可单独调整；字段与独立配置键均删除 |

`waveform.previewGradientTop`、`waveform.previewGradientMid`、`waveform.previewLoopFill`、`waveform.previewLoopBorder`、`waveform.previewPeakClip`、`waveform.previewPeakSafe` 没有实际绘制消费者，成员、默认值和独立配置键一并删除，不再保留无效色板项。File Viewer 的字段名、值、空状态、警告、表面、边界和坐标均遵循共享职责；裁剪与循环标记继续使用缩略图和 External Editor 共用的波形样式。

| 仪表绘制位置 | Harken 来源 |
|---|---|
| `meter.interaction.readoutBackground` | `popup.background` |
| `meter.interaction.readoutText` | `text.primary` |
| `meter.peakMeter.canvasBackground`、`meter.spectrum.canvasBackground`、`meter.spectrogram.canvasBackground` | `global.background.container.canvas` |
| `meter.peakMeter.trackBackground` | `content.background` |
| `meter.peakMeter.grid`、`meter.spectrum.horizontalGrid`、`meter.spectrum.verticalGrid`、`meter.spectrogram.grid` | `local.meter.grid`，默认继承 `global.component.grid` |
| `meter.interaction.crosshair` | `local.meter.crosshair`，默认继承 `global.component.crosshair` |
| `meter.peakMeter.tickText`、`meter.spectrum.axisText`、`meter.spectrogram.axisText` | `text.secondary` |
| `meter.peakMeter.label` | `text.primary` |

Meter 网格与坐标刻度数字直接使用各自颜色的完整 Alpha。主刻度、次刻度和零刻度使用相同系数。

| 视图 | 使用 Meter Grid 的绘制位置 | 叠乘比例 |
|---|---|---|
| Peak / Loudness（RMS、LUFS），内嵌刻度布局 | 水平网格和为标签让位后留下的线段 | 100% |
| Peak / Loudness（RMS、LUFS），独立刻度轴布局 | 水平网格及绘图区两侧竖线 | 100% |
| Spectrum | 横向 dB 网格、纵向频率网格及绘图区顶线 | 100% |
| Spectrogram | 横向频率网格及绘图区两侧竖线 | 100% |

蓝图内的 Meter 收起时使用内嵌刻度布局。独立 Meter 和展开后的蓝图 Meter 在宽度不足时也使用该布局。

Peak 和 Loudness 共用 Normal、Warning 和 Overload 三个渐变色。Loudness 的 RMS 模式把读数绘制为主电平柱。`local.meter.peak.holdline` 控制 Peak 左右声道和 Loudness（RMS、LUFS）的峰值保持横线，位于柱顶或其上方。保留值高于 −96 时绘制，峰值约保持 1 秒后回落。Spectrum 的实时曲线、曲线光晕及曲线下方到 −96 的填充都从 `local.meter.spectrum.gradient.low` 横向渐变到 `local.meter.spectrum.gradient.high`。光晕由宽到窄按 12、28、70（满值 255）的 Alpha 比例叠乘，填充自上而下按 210、160、105、34 叠乘淡出，色带位置沿用 `spectrum.fill*Stop`。`local.meter.spectrum.holdline` 控制频率峰值保持曲线。

Spectrogram 热力图使用五个数据色阶，依次是 `Spectrogram.Gradient.Low`（−78 dBFS）、`Lower.Middle`（−60）、`Middle`（−36）、`Upper.Middle`（−12）、`High`（0）。低于 −78 dBFS 的采样像素使用 Low，达到及超过 0 dBFS 的采样像素使用 High。旧 Peak 的外观自定义迁入 High，已有 High 自定义优先。

Spectrogram 先绘制全局 Canvas，再叠加 ARGB32 热力图。没有历史数据的像素透明，已采样的像素按热力色阶绘制，并保留色卡所设的 Alpha。旧 Floor 覆盖随职责退役清理。

当前 Meter、曲线和音源编辑器使用共用的 `AxisCrosshair` 绘制交错虚线。前景保留原 Dark `#272E3C` / Light `#B9C5D1` 预设色，对比底线继承 `content.background`，不新增可编辑职责，默认 Alpha 为 255，业务按 100% 绘制；浮动读数的文字继承 `text.primary`，底色继承 `popup.background`，同样不额外衰减。旧 `meter.interaction` 渲染位置也保留完整源 RGBA。

当前前端的 Loudness（RMS / LUFS）由 `MeterPanel` 调用 `PeakMeterRenderer`，与 Peak 共用色柱。旧 `LoudnessMeterRenderer` 的蓝、绿、橙三柱没有产品调用入口；已删除该绘制器、专属帧与样式、`meter.lufsMomentary/lufsShortTerm/lufsIntegrated` 三项职责及 `meter.loudness.*` 配置键。恢复 Harken 已保存设置时只移除这三项旧职责覆盖，其他配色与其他主题同名职责保留。音频测量能力不受影响。

VU 已退出产品入口。按用户要求删除遗留 `VUMeterRenderer`、专属渲染帧、`MeterStyle::VU`、默认值、色卡复制、职责绑定和全部 `meter.vu.*` 颜色及指标配置入口，并移除构建清单中的对应文件。

此前 `.temp/palette-alpha-review/palette-alpha-comparison.png` 的 03 使用了该旧绘制器，02 的浮动读数使用了旧渲染帧入口，不能代表当前前端的对应画面。本轮改用当前 `MeterPanel` 和 `CurveCanvas` 的实际渲染入口与示例数据核对，更新图为 `.temp/meter-color-review/meter-color-comparison.png`，沿用当前保存的 Dark 配色。`harken_studio` 与 `harken_studio_tests` 构建通过，58 项主题、资产、样式、仪表数据及历史图像测试通过；Dark / Light Alpha、交错虚线像素及当前组件样本共 44 项临时检查通过。QSS 归属检查与 `git diff --check` 通过，未改写用户设置。

| 节点绘制位置 | Harken 来源 |
|---|---|
| `nodeGraph.node.bodyNormal` | Blueprint 的 Node body background |
| `nodeGraph.node.headerBackground` | Blueprint 的 Node header background |
| 节点选中外框 | `state.activated` |
| `nodeGraph.node.contentLabel`、`nodeGraph.node.contentValue` | `text.primary` |
| `nodeGraph.node.titleText` | `text.primary` |
| `blueprint.edgeLabelText` | `text.secondary` |

旧主题包仍可使用 `nodeGraph.node.bodySelected` 键。节点绘制统一读取 `nodeGraph.node.bodyNormal` 作为主体底色。

## 对象颜色职责

对象默认使用共同界面角色，不按 Sound、Audio Layer、Bus、Receive Bus、Attenuation、Action 等类型分配颜色。Blueprint 节点标题和主体使用 Blueprint 分组中的背景职责，节点选中态通过描边体现。对象名称使用常规字重，名称文字和图标默认使用 `text.primary`。节点波形共用 `local.waveform.level.quiet` 与 `local.waveform.level.peak`。紧凑波形仍以透明度表达选择状态。

下列 18 个配置键及对应快照成员、内置值一并删除，不保留旧键兼容：

| 已移除的键组 | 数量与原用途 |
|---|---|
| `nodeGraph.sound/audioLayer/bus/receiveBus/attenuation/action/fallback` | 7 项，已无实际消费者的对象类型色 |
| `nodeGraph.header.sound/audioLayer/bus/receiveBus/attenuation/action/fallback` | 7 项，按对象类型区分的节点标题底 |
| `nodeGraph.role.source/parent/bus/receiveBus` | 4 项，按节点角色区分的波形色 |

用户对象色属于 `ProjectItem.color` 项目数据，设置、撤销和序列化不变；项目树图标色块、Timeline 对象剪辑和轨道继续读取它。Blueprint 原本未读取用户对象色，本轮不新增这一显示入口。音源失效、过期、播放等仍使用状态色；连接线和端口仍使用连接语义。

## 保留独立的颜色职责

| 类别 | 保留原因与范围 |
|---|---|
| 连接与运行状态 | 音频、控制、数值端口、路由、播放、暂停、虚拟化等表达不同含义，本轮不建立这些角色之间的新联动 |
| 专业数据 | Peak、RMS、LUFS、削波、波形模式、频谱色阶、相关度、衰减曲线与空间参数有各自的数据含义 |
| 彩色底上的文字 | 时间线剪辑使用主要前景色。削波标签使用仪表的文字颜色 |
| 项目对象标记 | 用户手动指定的轨道、对象颜色属于项目数据，主题切换不改写它们 |
| 固定数据视觉 | 声谱图固定插值色阶仍作为连续数据映射处理，不替换成 UI 强调色或分类色板 |

启动绘制器使用内置的一套四档波浪色、Logo 扫光色和底板色，不随主题、色卡或深浅模式变化。启动窗口的文字、进度条和尺寸继续使用主题样式。


此前深色启动动画的验收使用临时 Renderer 副本在交换缓冲前读回实际 OpenGL 首帧，不添加产品调试接口。历史记录位于 `.temp/color-customization-qa/`：`startup-restored-blue.png` 验证原四档蓝色及原 Logo 灰白；`startup-independent-ui.png` 验证修改界面强调色、主次文字色不影响波浪与 Logo；`startup-wave-custom.png` 验证波浪独立覆盖及底板对已有面板背景的复用。像素计数见 `startup-restored-verification.json`，设置入口见 `startup-palette-final-window.png`。这些记录不代表新增 Light 或外部主题 Logo 绑定的验收结果；早期 `startup-dark.png`、`startup-amber.png`、`startup-custom.png` 记录的是已撤销的通用界面颜色联动。

旧版启动配色的 Alpha 验证使用隔离设置加载实际启动 Renderer，读回默认四色、四槽统一 Alpha 0/128/255，以及四槽分别为 0/64/128/255 的五组画面。Logo 外像素的默认 RGB 与原四档一致，透明度合成符合前景与 `workspace.background` 的混合值（允许 1 级量化误差），最终窗口表面保持不透明。14 项像素检查通过，临时设置已恢复；截图为 `startup-alpha-*.png`，记录为 `startup-alpha-report.json`。

## 默认视觉变化边界

以下记录颜色收束阶段的历史变化。2026-10-31 的文字职责调整以本文前述 Harken 职责与领域绑定表为准。

共同来源保持现有四级文字、青色强调和深色工作区的值。Settings、File Viewer、Publisher 等字段名统一至次要文字；多行输入与只读有效值统一至主要文字。普通滑条、旋钮及被收束的曲线、仪表背景和边框保持原默认色。

节点字段名和连线标签由 `#AEB3BD` 改为 `#AAAAAA`，节点字段值由 `#E8E9EC` 改为 `#E0E0E0`。节点标题底取消类型色，统一为共享标题背景 `#1B2130`，默认标题文字由白色归入 `#E0E0E0`；普通节点波形取消角色色，统一使用现有 Blueprint 波形色 `#0FB5A8`，保留选中与未选中的透明度差异。未开放的独立 File Viewer 预览播放头由私有红色 `#FF6464` 改为与 Timeline 一致的 `#4CAF50`。其余被收束领域槽位保持原默认 RGBA，包括原有透明度。

实现入口：`HarkenStudio/Source/Core/ThemeSnapshot.h`、`ThemeColorResolver.*`、`BuiltinTheme.cpp`、`ThemePackageLoader.cpp`、`QtControlSkin.cpp`、`HarkenStudio/Resources/styles/dark_theme.qss`。公共表格和 Inspector 的其他外观边界见 [tables.md](tables.md) 与 [inspector-tables.md](inspector-tables.md)。

## 实际组件验收（2026-10-28）

使用当前构建的完整 Studio、内置深色主题和复制的 Playback 示例工程，隔离 QSettings 与 Hub 用户目录，通过 Studio 自带 IPC 和临时 Qt 进程内探针抓取实际窗口、状态和 palette。临时入口复用产品 Main、组件、资源和链接库；未新增产品接口。截图及响应记录位于本地 `.temp/color-ui-audit/`，不入仓。

| 范围 | 已核对内容 | 结果与边界 |
|---|---|---|
| Blueprint、Inspector | 实际节点、连线、字段名和值、选中对象、表格引用 | 未见明显配色或布局破坏 |
| Preferences | Appearance、Shortcuts、Layout、AI Agent、Extension；悬停及禁用 | 字段名、值、占位和禁用层次正常 |
| ObjectRef | 普通、只读、继承、悬停、禁用 | 补齐只读与禁用文字规则；有效只读值 `#E0E0E0`，禁用 `#555555` |
| 分段数值控件 | Inspector 的 Loop 数值编辑、实际焦点、选中文字、禁用 | 编辑值改用 `#E0E0E0`，禁用 `#555555`；选择高亮保持独立职责 |
| Timeline | 临时 Track 与实际音源 clip、名称、波形、坐标、网格 | 未见明显配色破坏 |
| Meter | Peak、Loudness、Spectrum、Spectrogram 的实际窗口 | 空闲状态的坐标、网格、引用和模式选择正常；未覆盖活跃电平、削波和完整热力色阶 |
| External Editor 的音源裁剪 | 从 Inspector 波形缩略图打开；Trim In、Trim Out 数值弹窗 | 补齐 `formLabel`；实测标签 `#AAAAAA`，输入与选择高亮正常 |
| 独立 SourceEditorPanel 组件 | 实际音源、元数据、范围字段、禁用态、波形与播放头绘制；360、480、800、1200 像素宽度及往返切换 | 9 个元数据标题完整显示，范围字段两列/四列均占满可用宽度；正式入口仍为 `FeatureDisabled`，以真实组件独立窗口验收 |

本次修复三类遗漏：ObjectRef 只读/禁用文字、分段数值编辑文字、裁剪弹窗字段名。不新增独立颜色项。

SourceEditorPanel 的元数据标题零宽度问题已修复：恢复 QLabel 默认宽度策略，使布局保留标题的文本宽度。范围字段重排时同步清理非活动列的伸展权重，修复窄窗口仍给空白列分配宽度的问题。四种宽度均测得 9 个标题宽度足以容纳文本，字段名 `#AAAAAA`、字段值 `#E0E0E0`、禁用文字 `#555555`；记录在 `.temp/color-ui-audit/source-followup.json`。播放头用实际组件的时钟驱动绘制核对，未将其计作音频播放链路验证。

Windows 桌面控制服务在本次环境不可用；以上为真实 Qt 窗口与组件渲染验收，不覆盖操作系统合成结果、多屏 DPI 和原生输入链路。早先代表性控件样张的像素变化比例不能外推为整套 Studio 的变化比例。

当前构建通过；首轮验收相关 CTest 共 15 项通过，Source Editor 补充整理后的主题与音源相关 CTest 共 13 项通过，两轮各有 1 项符号链接环境测试跳过。QSS 归属检查与 `git diff --check` 通过。

取消对象类别色后的构建通过，主题、项目树和信号图相关 CTest 共 16 项通过、1 项符号链接环境测试跳过。使用实际 `NodeItem` 绘制入口检查 8 种类型/角色组合与 6 种显示状态，共 48 组：标题底均为 `#1B2130`，同状态下的波形像素一致；选中、悬停、播放描边和注入的标题异常状态可辨。组合样张位于 `.temp/color-ui-audit/object-colors-nodes.png`；其中异常色是直接设置组件状态的绘制核对，不代表每种对象都存在音源异常业务。完整 Studio 的实际 Layer、Master Bus 节点也已核对，截图位于 `.temp/color-ui-audit/object-colors-studio.png`。
