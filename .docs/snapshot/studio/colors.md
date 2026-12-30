# Studio 外观设置

Preferences → Appearance 中的内置主题 Harken 提供 Dark（默认）和 Light 两张色卡。

| 设置 | 保存范围 | 行为 |
|---|---|---|
| Theme / Color Palette | 当前用户 | 切换主题采用目标主题的默认色卡，重新加载和重启保留已选主题与色卡 |
| Colors | 当前主题的当前色卡 | 按类别和名称筛选，Role、Color、Palette Default 分别显示用途、当前值与默认值 |
| Typography | 当前主题 | 按文字用途选择主题或系统字体，调整字号和字重。Dark 和 Light 共用 |
| Spacing & Sizing | 当前主题 | 按组调整 18 项基础尺寸，可恢复单项或当前主题全部尺寸 |
| Editor Scale | 整个界面 | 50%、60%、70%、80%、100%（默认）、125%、150%、175%、200%、250%、300%。缩放快捷键逐档切换 |

## 编辑与恢复

| 操作 | 影响范围 |
|---|---|
| 编辑颜色 | 支持 `#RRGGBB` 和含透明度的 `#AARRGGBB`，实时预览。OK 保存，Cancel、Esc 或关闭撤销本次预览 |
| 局部颜色跟随全局 | 改变全局颜色时，引用它的局部项一起变化。Override current color 将当前值固定为独立颜色 |
| Reset Selected / Reset All | 分别还原选中项、当前色卡的全部颜色，包括默认的跟随关系。其他色卡不受影响 |
| 切换或关闭 Preferences | 已提交的更改保留。取消颜色预览不会撤销期间单独修改的缩放比例 |
| 调整缩放 | 字号、图标和控件同步缩放。保留窗口大小和最大化状态，不改写蓝图位置、画布缩放、时间线或曲线数据 |

## 全局配色

下表为 Harken 常用颜色的默认值。同一格有多项时按左列顺序对应。

| 分组与颜色 | Dark | Light | 影响位置 |
|---|---|---|---|
| Foreground · Primary | `#F2F4F5` | `#202B38` | 正文、字段名与值、菜单、对象名和常态操作图标 |
| Foreground · Secondary | `#9BA1A7` | `#506174` | 说明、列头、占位提示、刻度、单位与日志类别 |
| Foreground · Title / Opposite | `#F7F8F9` / `#060809` | `#202B38` / `#FFFFFF` | 分节与分组标题 / 激活底色上的文字和图标 |
| Background · Workspace / Panel | `#030405` / `#111316` | `#BCC7D3` / `#EEF2F6` | Dock 之间的背板 / 面板和对话框主体 |
| Background · Dock / Raised | `#1B1D21` / `#212326` | `#DCE4EC` / `#FAFCFE` | Dock 标题与页签 / 菜单、下拉列表、读数浮窗和 Assistant 用户消息气泡 |
| Background · Container.Content / Fields | `#0D0F12` / `#121315` | `#FFFFFF` / `#FFFFFF` | 分类页、树、列表 / 围框内的表单与属性区 |
| Background · Container.Canvas | `#08090A` | `#FFFFFF` | 时间线、波形、曲线、仪表的绘图区 |
| Background · Border.Panel / Zone | `#000000` / `#282A2D` | `#BCC7D3` / `#BCC7D3` | 面板外框 / 面板内分区与分隔线 |
| Component · Table.Background.Shell / Content | `#1C1E21` / `#111316` | `#E2E8EF` / `#FFFFFF` | 表头、表尾和固定标尺 / 单元格与表体留白 |
| Component · Table.Border / Grid | `#2A2D31` / `#3F4143` | `#8D9EAF` / `#939FAB` | 表格与图表边框、行列线 / 时间轴、曲线与波形的刻度和网格，标尺上的刻度用原色，画布上的网格线减淡 |
| Component · Button.Background / Input.Background | `#34373C` / `#0A0B0D` | `#E8EDF3` / `#E8EDF3` | 普通按钮 / 文本、数值和对象引用输入区 |
| Component · Selected | `#2B5275` | `#C2D4EC` | 文本选区、树行、列表、单元格和分段开关当前项，保留原有图标和状态文字颜色 |
| Overlay · Hover / Disabled | `#1BF2F4F5` / `#9C111316` | `#14202B38` / `#B4EEF2F6` | 悬停和禁用遮罩，透明度控制下层颜色的可见程度 |
| State · Activated / Marked | `#33B6E5` / `#124A5C` | `#007B8B` / `#CEE2E8` | 当前焦点与激活控件 / 自定义设置、快捷键和 Match 命中项 |
| State · Playing / Stop | `#3DBA4E` / `#F0524F` | `#217A45` / `#C53642` | 播放头、正在播放的蓝图节点及连线 / 停止控件 |
| State · Success / Warning / Error | `#3DBA4E` / `#F0A030` / `#F0524F` | `#217A45` / `#A76400` / `#C53642` | 任务结果、无效引用、连接有效性与警告、错误日志 |

## 局部配色与共享关系

| 分组 | 独立控制 | 默认关联 |
|---|---|---|
| Toolbar | 播放源、远程、采集和复位各有颜色 | Play / Stop 跟随 Playing / Stop，锁定试听跟随 Activated。Light 的工具栏底色和控件跟随全局面板与按钮，Dark 使用独立颜色 |
| Blueprint | 节点标题、主体、端口、连线、网格、阴影 | 画布跟随 Canvas，端口底色与符号跟随 Activated / Opposite。选中节点用渐变描边，播放状态单独着色 |
| Timeline | 标尺主刻度与副刻度的底色、轨道头、轨道正文、选中的轨道、片段、Entry 与 Exit、Offset（片段内延迟发声的位置） | Light 的轨道头和正文跟随 Fields / Canvas，Dark 独立。标尺主刻度的底色也用于淡变编辑器的标尺。标尺四周使用 Table.Background.Shell，空轨道区使用 Canvas，游标跟随 Playing |
| Waveform | Quiet / Peak 按振幅着色，Trim 控制裁剪手柄和循环区，Ruler 是音源编辑器波形上方的时间标尺 | File Viewer、音源编辑器和蓝图共用波形颜色。标尺跟随 Table.Background.Shell，淡入淡出使用 Curve 的 Fade |
| Curve | Volume、Pitch、Fade、Filter | 曲线、端点和手柄同色，悬停时叠加 Overlay · Hover。Fade 同时控制音源淡变和 Transition 的曲线，Filter 控制滤波器的总响应曲线。播放头跟随 Playing，变量绑定曲线按 Series 的七色循环 |
| Meter | Peak、Spectrum、Spectrogram 的渐变与保持线 | Peak 和 Loudness 共用正常、警告、过载色。网格独立，十字线跟随 Crosshair |

工程对象色用于树图标色块和时间线片段，优先于默认片段底色。Blueprint 节点使用主题配色，不读取对象色。选中行、当前分类和焦点页签分别使用选中底色、内容底色和激活标记。

## 排版与尺寸

| 文字 | 默认字号 | 用途 |
|---|---|---|
| Body | 10 pt | 字段、菜单、按钮、表格、Dock 页签和常规数值 |
| Title | 11 pt | 页面和内容标题 |
| Caption | 9 pt | 刻度、副标题、元数据与提示 |
| Monospace | 跟随 Body | 命令、代码与需要对齐的日志 |

比例字体优先 Inter，其次 Segoe UI。Family 可按名称筛选系统字体，缺少所选字体时显示实际替代字族。可选字号 6–72 pt，字重 1–1000。

| 尺寸 | 100% 缩放下的逻辑像素 | 典型用途 |
|---|---|---|
| 间距 | 2、4、8、12、16、24 | 控件、分区、面板留白 |
| 圆角 | 2、4、6、8 | 小控件、普通控件、容器 |
| 边框 | 1、2 | 常规线、强调线 |
| 控件高度 | 20、20、32 | 紧凑按钮、标准输入框、蓝图标题 |
| 图标 | 16、20、24 | 复选框与箭头、工具栏图标、菜单图标栏 |
