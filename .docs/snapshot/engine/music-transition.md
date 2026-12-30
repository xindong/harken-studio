# 互动音乐交接与验收

当前 Studio 导出的 Init 和内容 Pack 都使用 V21 定义分区，见 [Studio 分区版本](../../../HarkenStudio/Source/Tooling/PackBuild/include/harken_studio_build/PackFormatV2.h)。重新导出工程仍会得到 V21。引擎可以加载和试听 V22 音乐分区，当前 Studio 尚未接入这种编排的导出和试听。

以下说明供实现 V22 导出器和试听接入时使用。V21、V22 指定义分区的 `bodyVintage`，与 Pack 文件头的 `formatVersion` 分开。

## V22 音乐分区的输入要求

- 在每个平台解析列表、声部归属和继承后的速度与拍号。Segment 以 Entry 为零，弱起使用负 tick，每四分音符 960 tick。独立段落 Track 的坐标和交接淡变的偏移、时长用纳秒。单独播放声部要通过 isolatedStems 提供所属 Segment 的时间上下文和祖先链。即使父 Container 的播放列表未使用该声部，它的 Action Pack 也能和整个 Segment 的 Pack 一起加载。已加载的祖先必须与声部声明的身份、指纹和时钟一致。
- 用 MusicProgramView 表达节点、子项、列表行、规则和曲线。规则端点区分 Any、None、Child。列表行的 Repeat 和 Queue 的 Loop 分开，有限次数写总播放次数，无限写 total 为 0、infinite 为 1。Match Live 响应带时间戳的变量写入，evaluationPeriodFrames 保持为 0。
- 先确定子对象引用和指纹，再由子向父更新 expectedMusicFingerprint 和 ComputeMusicProgramFingerprint。将视图交给 ContainerWorldInstallViewV1.musicProgram，设置 kCurrentWorldBodyVintageV22 和 kWorldCapabilityMusic。引擎内的 `EncodeCurrentWorldBodyV22` 可用于校验和编码整个分区，导出器的写入布局见 [PackMusicBody.h](../../../HarkenEngine/Schema/Pack/current/PackMusicBody.h)。同一分区不能再写旧 Track、Segment、Container 和 Transition 表。
- 接入 V22 音乐编排时，内容 Pack 的定义分区使用 V22，Init 的定义分区保持 V21。用 Vn_ActivateCanonicalPackSetV2 检查同批文件及激活报告。

## 引擎接收 V22 实时试听数据的方式

沿用 VnPreview_PrepareProjectV4，在最内层描述符中设置 bodyVintage = 22，body 和 bodyBytes 指向一份完整的 V22 工程数据。复用导出的编排转换，补齐本次试听所需的变量、属性、引用对象和 Action。Preview 不读取 Pack 文件头，也不会另行查找 Init 或其他内容包。总线、音量、发送和效果器仍通过原有的工程描述符提交。

准备成功后可以释放输入字节。提交前按 Sound ID 注册常驻 PCM 或 Vorbis，注册得到的内容版本必须与工程一致。调用 VnPreview_CommitProject，等待 VnPreview_ProjectIsOpen 确认该次返回的工程代次已开放，再触发 Vn_PostAction 或用 VnPreview_PlayPlayable 直接试听对象。准备或提交失败时保留原来的工程。临时背压可以重试，放弃提交时调用 VnPreview_CancelProject。

段落层的 Random、Sequence 使用 Single 时只选一次。选中行的 Repeat 决定总播放次数，无限重复持续到停止或遇到上层播放边界。每次重复都创建新的子实例，前一次 Exit 对齐下一次 Entry，保留尾音和弱起，不加淡变。重复不会再次推进顺序、Avoid Repeat 或 Shuffle。计算结束点和从中途开播时都计入 Repeat。跳到最后一次的尾音中，会从对应位置继续播放到尾音结束。已跳过的前一次尾音不会补播。声部层的 Container 不支持 Repeat。

可用 Entry 和 Exit 对齐交接，暂不支持按 Custom Marker 离场，也不支持依赖自定义标记的 Next Marker 量化。Studio 应在转换时指出涉及的对象，不能把这些设置改成另一种播放行为。

## 变量与时间边界

游戏触发 Action 后按常规设置变量并持续调用 Vn_Update。Next Beat 和 Next Measure 取严格晚于变量到期帧、且仍能发布的第一个有效拍点或小节线。Exit 也作为最后一个候选点。没有时钟或后续拍点时退化为 Immediate。

对无需流式准备和声部参数绑定的常驻音乐，新的按拍切换可以使用尚可写入的音频页。若 A 到 B 的交接尚未开始，改选 C 时，撤销 B 和安排 C 使用同一条可写边界。有限 Clip 内的最后一个拍点仍可交接，目标只能播放到 Clip 结束。已经发布的时间段不能回写。

绑定需要参数准备时间。流式素材就绪时，如果原交接点仍可执行，Stay on Time 保留该交接点，弱起按原速播放剩余部分，只压缩交接点前的淡入。原交接点已错过时，重新寻找能容纳完整提前量的时刻。Postpone 始终保留完整提前量。有限的 Source 无法延长到目标就绪时，应检查失败记录和资源容量。

Blend 选择 Fixed 时，按起播时的变量值确定各子对象的增益，之后的变量写入不改变这些增益。Live 继续响应变量。两者都不冻结独立的属性 Binding。

对于定时播放，若先前的流已结束但工作线程仍在释放槽位，引擎可在原定安装截止时间内收到释放通知后重试。槽位仍被活动流占用时，容量不足仍可能返回 VN_NO_STREAM。验收时同时核对 Vn_QueryActionStep 的结果和首个非静音采样帧。

以混音帧计算延迟。设每块 B 帧，宿主每 S 块完成一次更新，发布提前量为 L 块。在宿主按期更新、常驻资源就绪且无资源争用时，Immediate 无弱起、无淡变的测试上界为收到写入后 S × B 帧内决策、(L + S) × B 帧内切换。除以采样率得到秒。按拍等待、提前量、解码和宿主停更不在这个上界内。没有适用于所有平台和内容的固定毫秒上限。

## 生命周期与容量

- 嵌套按音乐树的实际路径、选择工作量、并发实例和声部预算核验。不要把旧表的默认 8 层作为 V22 的编辑限制。区分缺少功能 VN_CAPABILITY_UNAVAILABLE、容量不足 VN_PACK_RESIDENT_CAPACITY 和暂时无法提交 VN_BACKPRESSURE。
- 兼容的试听修订保留已经排定的交接和正在播放的实例。后续交接读取新规则，新实例读取新内容。
- Vn_ControlMusicAction 和 Unity 的 ActionFiring.ControlMusic 控制整组播放。暂停冻结逻辑时间，恢复后继续。Query 和 Seek 的 positionFrame 都从该音乐内容的起点计数，包含弱起。Seek 使旧的待执行交接失效，按指定位置和变量重新定位。Stop 结束持续监听的 Match Live 和 Live By Region。

## 如何核对一次切换

开发版先把 VnMusicTransitionV1.structSize 设为结构体大小，从序号 0 调用 Vn_MonitorReadMusicTransition。调用成功后用记录的 sequence 继续，sequence 为 0 表示本次读完。先检查 droppedBefore，再按 firing、transportGeneration、ownerInstance、transition 和 attempt 区分播放与重排。

| 核对内容 | 记录 |
|---|---|
| 选择与规则 | sourceId、targetId、ruleOrdinal，空端点的 ID 为零 |
| 输入与决策 | receivedFrame、dueFrame、decisionFrame、immutableThroughExclusive |
| 计划与渲染 | lockFrame、syncFrame、sourceEndFrame 对照 actualStartFrame、actualSyncFrame 和实际 PCM |
| 退化、顺延、撤销与失败 | exitReason、enterReason、timingReason、result |

时间戳为绝对混音帧，未发生的帧为 UINT64_MAX。Complete 表示 Source 结束，可能早于或晚于 Synced。关闭 Post-Exit 后若目标的弱起跨过源的 Exit，源应在 Exit 停止，目标继续，交接点仍落在目标的 Entry。

Studio 接入 V22 后，联合验收时用同批导出的 Init、内容和外置媒体，在 Studio 与 Unity 重放相同的变量序列。逐项核对 18 个案例的声部、拍点、尾音、弱起、取消和定位，补测不同平台列表、常驻与流式切换及长时间循环。引擎宿主的 PCM 回归不能代替这些工程和听感验收。
