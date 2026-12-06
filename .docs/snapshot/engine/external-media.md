# Pack 引用的 SMF 媒体

游戏激活 Init 和 Content Pack，再触发 Action。每个 Sound 在 Content Pack 里指定媒体 ID、包内或包外、常驻或流式。PCM 与 Vorbis 使用相同的四种组合。两个 Sound 可以引用同一个媒体 ID，分别选择读取方式。

| Sound 的设置 | 音频存放位置 | 引擎何时读取 |
|---|---|---|
| 包内常驻 | Content Pack 中的完整 SMF | 激活时载入 |
| 包内流式 | 同样的 SMF | 登记包内范围，按播放位置读块 |
| 包外常驻 | 平台的 Media 目录 | 激活时读完并关文件，下次重新加载 Content Pack 时更新 |
| 包外流式 | 同一个目录 | 激活时查文件是否存在，准备播放时打开。多个声部共享文件，各自推进播放位置 |

**集成接法。** 使用 `Vn_ActivateCanonicalPackSetV2` 激活整组 Pack，使用 `Vn_PostAction` 播放。给 Init 的是文件路径时，默认媒体目录是该文件旁的 `Media/`。也可以在引擎初始化后先调用 `Vn_SetMediaRoot`，传入媒体目录的绝对 UTF-8 路径。Unity 绑定可用 `MediaFiles.SetRoot`。默认语言的文件名是 `<媒体ID>.smf`，本地化文件是 `<语言>/<媒体ID>.smf`。文件名使用 `ObjectIdString` 的 36 字符形式。外置媒体按 ID 查找，更新媒体内容可以保持原 ID。

Unity 通过 `PackBootstrap.StartDirectory` 加载平台目录时，会自动使用同目录下的 `Media/`。Init 可以是普通文件或 gzip 压缩文件。普通 Action 的 `.bytes` 文件按路径检查和加载，包内流式媒体从该文件按需读取。gzip Action 会解压为内存来源，适用于常驻媒体或包外流式媒体。

引擎的 ABI 1.9 提供 `Vn_InspectPackExternalMediaV1`。第一次用空缓冲取条目数与语言字符串总字节数，第二次填充结果。ID 和语言一起区分文件。检查包内目录时无需打开外置文件。

**写包合同。** kind 30 的目录 ID 是 Sound ID，记录媒体 ID、位置、读取方式与 UTF-8 语言。kind 31 的目录 ID 是媒体 ID，记录内嵌 SMF 在 Pack 中的绝对偏移、长度和 SMF 元数据校验值。多个 Sound 可以只写一份 kind 31。嵌入字节和外置文件来自同一份转换输出。[Pack 结构定义](../../../HarkenEngine/Schema/Pack/current/PackMedia.h)

**SMF 文件头。** 固定头为 104 字节，采用小端。头内记录标识 `HARKSMF1`、版本、编码、采样率、声道数、总帧数、循环起止帧，以及校验表和音频数据的偏移、长度与校验值。各偏移相对当前 SMF 的首字节。头后是每 16 KiB 音频数据的 64 位校验值。PCM 每 4,096 帧组成一块，块内各声道依次存放，末块缺的采样补零。Vorbis 保存编码设置、定位表和压缩音频包。这里的文件头描述媒体，声音起播沿用引擎已有的预读缓冲。[文件头定义](../../../HarkenEngine/Schema/Pack/current/PackMedia.h) · [生成与读取样例](../../../HarkenEngine/Test/UnitTest/SmfMediaTest.cpp)

**加载失败。** 包内流式需要文件路径或可按偏移读取的 Pack 来源。把含包内流式引用的 Pack 当作整块内存提供会返回 `VN_CAPABILITY_UNAVAILABLE`。包外文件缺失、常驻文件损坏或常驻预算不足时，激活失败，上一批声音仍可使用。包外流式在准备时读取文件头，播放时校验实际读取的块。

## 按媒体 ID 提供外置 SMF

ABI 1.10 起，在 `Vn_Init` 成功后用 `Vn_SetMediaSourceResolverV1` 注册媒体来源，再用 `Vn_ActivateCanonicalPackSetV2` 加载 Pack。Init 和内容 Pack 可以用 `VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE` 提供。Pack 和包外 SMF 都使用同一个 `VnByteSourceDescV1` 描述长度、按偏移读取和释放方式。平台适配可把偏移映射到容器中的资源条目。长度和偏移均相对于该条目的首字节。

- `resolve(userData, mediaId, utf8Language, outSource)` 使用 Pack 里的媒体 ID 与语言。默认语言是空字符串。查不到返回 `VN_CONTENT_NOT_LOADED`。引擎检查流式资源是否存在时传空的 `outSource`，此时只查目录，不打开资源。
- 常驻资源在激活时打开并读全。流式资源在准备播放时打开，已有准备或在播声音共享同一份来源，各自维护播放位置。一次成功打开交给引擎一份独立租约，写入来源描述的 `structSize`、零标志、`byteLength`、`userData`、`readAt` 和 `release`。即使后续校验失败，引擎也会释放成功交付的来源。失败的打开由提供方自行清理。
- 同一来源的读取可能并发。每次读取都按给定偏移执行，可以返回正数短读。借用的目标缓冲和取消视图只在该次调用内有效。等待期间轮询 `isCancelled`，取消后返回 `VN_BYTE_READ_CANCELLED`。读取全部结束后引擎调用一次来源的 `release`。回调不得重入引擎或跨 C ABI 抛异常。
- 注册成功交付一份解析器租约，注册失败仍归调用方。更换解析器或调用 `Vn_SetMediaRoot` 选择目录后，已激活的 Pack 继续使用原有来源。平台保留解析器上下文及回调函数，直到引擎调用解析器自身的 `release`。引擎关闭也会排空在途读取并释放租约。

## 旧版逐声注册

 游戏使用的独立媒体文件

同一个声音只需一份 `.vcm`。游戏向 Runtime 注册声音 ID、文件路径和加载方式。PCM 和 Vorbis 都支持常驻和流式。常驻注册读完并关闭文件，Vorbis 保持压缩。流式注册预先校验文件，保留文件来源、索引和校验信息，播放时再分段读取。外部文件必须能打开，注册成功后按工程中匹配的 Sound 和加载方式触发 Action。

C 接口为 `Vn_RegisterMediaFile`、`Vn_UnregisterMediaFile`。Unity 使用 `MediaFiles.Register`、`MediaFiles.Unregister`，方式为 `MediaLoadMode.Resident` 或 `MediaLoadMode.Stream`。这组接口从 ABI 1.7 提供。旧 PCM `.stream` 继续使用原有入口。现行提取工具输出 .smf，供新 Pack 的媒体引用使用。

提取工具会保留原 Pack 中的媒体。游戏使用包外文件时，Action 定义要引用相同的声音 ID 和内容修订，并选择对应的加载方式。已经从 Pack 加载的声音占用该 ID，再注册同一 ID 会返回 `VN_IN_USE`。

## VCM 第 1 版

| 偏移 | 文件内容 |
|---:|---|
| 0 | 8 个 ASCII 字节 `HKVCM001` |
| 8 | 76 字节的 Pack 媒体描述 `HkPackMedia`。记录声音 ID、编码、采样率、声道、帧数、数据位置与大小、整段音频的校验值和循环范围 |
| 84 | 4 个保留字节，必须全为零 |
| 88 | 前 88 字节的 FNV-1a 64 位校验值，小端 |
| 96 | 音频数据直到文件末尾。PCM 是分声道的 32 位浮点采样。Vorbis 使用正式 Pack 已定义的压缩数据布局，含解码设置、定位表及带长度的音频包 |

注册的 ID 必须与文件一致。启用循环时显式写入起止帧，终点不包含在循环内。文件的音频数据可以直接复用相同编码的 Pack 数据。Studio 转换缓存使用同样的扩展名，但文件头和用途不同。

## 流式起播的字头

[需求 #296 第 4 节](https://github.com/xindong/harken-studio/issues/296) 中的字头是一段随 Pack 加载的可播音频。它要覆盖作者指定的时长，记录字节数和可播帧数。Vorbis 需要包含解码头和完整的音频包。外部文件尚未打开时应能从 Pack 起播，随后从正确位置接入外部数据。

当前正式 Pack 没有保存这段音频及覆盖范围的字段。外部 VCM 的 96 字节只描述文件。Runtime 从外部文件预先读入播放缓冲后才开始出声。旧原型验证过从字头跨到外部文件，正式导出和游戏播放仍缺这条链路。
