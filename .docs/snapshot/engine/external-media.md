# 游戏使用的独立媒体文件

同一个声音只需一份 `.vcm`。游戏向 Runtime 注册声音 ID、文件路径和加载方式。PCM 和 Vorbis 都支持常驻和流式。常驻注册读完并关闭文件，Vorbis 保持压缩。流式注册预先校验文件，保留文件来源、索引和校验信息，播放时再分段读取。外部文件必须能打开，注册成功后按工程中匹配的 Sound 和加载方式触发 Action。

C 接口为 `Vn_RegisterMediaFile`、`Vn_UnregisterMediaFile`。Unity 使用 `MediaFiles.Register`、`MediaFiles.Unregister`，方式为 `MediaLoadMode.Resident` 或 `MediaLoadMode.Stream`。这组接口从 ABI 1.7 提供。旧 PCM `.stream` 继续使用原有入口。需要从导出的 Content Pack 取得游戏文件时，使用 [harken_extract_media](../../../HarkenEngine/Tool/Host/README.md#extract-a-standalone-media-file)。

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
