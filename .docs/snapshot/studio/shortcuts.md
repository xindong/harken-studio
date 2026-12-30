# 快捷键与试听

## 默认键位

| 命令 | Windows | macOS 默认映射 | 操作对象 |
|---|---|---|---|
| Save Project | Ctrl+S | ⌘S | 当前工程 |
| Preferences | Ctrl+, | ⌘, | 偏好设置 |
| Undo | Ctrl+Z | ⌘Z | 当前工程 |
| Redo | Ctrl+Y | ⇧⌘Z | 当前工程 |
| Cut | Ctrl+X | ⌘X | 对象树、曲线 |
| Copy | Ctrl+C | ⌘C | 对象树、曲线 |
| Paste | Ctrl+V | ⌘V | 对象树、曲线 |
| Delete | Delete | ⌦ | 对象树、曲线、Timeline 标记与片段 |
| Select All | Ctrl+A | ⌘A | 曲线点 |
| Duplicate | Ctrl+D | ⌘D | 对象树 |
| Zoom In | Ctrl+= 或 Ctrl++ | ⌘= 或 ⌘+ | 界面缩放 |
| Zoom Out | Ctrl+- | ⌘- | 界面缩放 |
| Play/Stop | Space | Space | 按焦点切换试听 |
| Reset Container | 未绑定 | 未绑定 | 当前试听的 Random / Sequence 容器 |
| Audio Settings | 未绑定 | 未绑定 | 设置中可见，暂无操作入口 |

Preferences → Shortcuts 为每个命令保存一个键序列。macOS 列为默认键位映射，⌘ 表示 Command，⇧ 表示 Shift，⌦ 表示向前删除。

## 设置与焦点

| 场景 | 生效范围 |
|---|---|
| 录入、清除或恢复单项 | 跨面板立即生效并保存，关闭设置不回滚。替换冲突键位或恢复全部需确认 |
| Edit 菜单 | 使用菜单打开前的焦点。无可执行目标时禁用，清除键位后仍可点击菜单 |
| 文本与原生列表 | 优先使用控件内建键位，不随业务命令重绑。文本编辑受选区、只读和剪贴板限制 |
| 对象树 | 只操作焦点所在树的本地选区。可配置的 Select All 不作用于对象树 |
| 曲线 | 剪切与删除限可编辑点，粘贴受数据和点数限制。曲线预设只改变所选点至右侧下一点之间的区段，最右点不可应用 |
| Timeline | Delete 作用于所选标记或本地选中的片段。单击片段不改变试听目标 |
| Save Project | 保存前提交正在编辑的有效工程设置 |

## 试听目标

| 场景 | 结果 |
|---|---|
| 选择对象 | 主动选中可试听对象时更新目标。切换焦点、清选或选中不可试听对象保留原目标。选中 Segment 内的 Track 或 Container 时，目标为所属 Segment |
| Selection Editor | Random、Sequence、Match 的 Child 行可指定目标，清选回到当前容器 |
| 点击对象树或 Blueprint 的耳朵图标 | 锁定后可继续编辑其他对象。解锁时跟随最近选择的有效目标，删除锁定对象或关闭工程会清除锁定 |
| 鼠标点击 Play / Stop | 两个按钮分别发起和停止播放，快捷键 Play/Stop 按焦点切换。可见的时间线正显示试听对象时，从它的游标处开始 |
| File Viewer 内按 Play/Stop | 切换原文件试听，失败时不转向对象 |
| 其他位置按 Play/Stop | 有对象在试听时停止，否则播放当前目标。模拟模式、无有效目标时拒绝 |
| Reset Container | Single 清选择记忆，Queue 清当前发声体的队列记忆。固定 Control 不改变重置目标 |

## 固定操作

| 场景 | 按键 | 结果 |
|---|---|---|
| 可排序表格行 | Alt+↑ / ↓ | 上移或下移所选行 |
| Transition | Delete | 删除所选可删除规则 |
| Timeline 编辑游标可见时 | Home / End | 移到内容开头或结尾 |
| Timeline 左侧轨道，按 Tab 选中 | F2、Alt+↑ / ↓ | 重命名，在同一层内上移或下移 |
| Timeline 拖动、框选、放置预览 | Esc | 取消当前操作 |
| 分段数值编辑 | Return、Enter 或失焦 / Esc | 提交 / 取消 |
