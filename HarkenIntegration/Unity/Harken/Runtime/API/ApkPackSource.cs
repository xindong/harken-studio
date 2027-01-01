using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace Harken
{
    // APK ZIP entries stored without deflate are contiguous file ranges.
    internal sealed class ApkPackSource
    {
        private readonly Dictionary<string, Entry> entries = new Dictionary<string, Entry>(StringComparer.Ordinal);
        private readonly Dictionary<string, Entry> media = new Dictionary<string, Entry>(StringComparer.Ordinal);
        internal sealed class Entry
        {
            internal string Path;
            internal long Header, Length, Directory;
            internal ushort Method;
            internal string Name;
            internal ApkRange Open()
            {
                if (Method != 0) throw new InvalidDataException("Random-access APK assets must be stored uncompressed: " + Name);
                var file = File.OpenRead(Path);
                try
                {
                    using var reader = new BinaryReader(file, Encoding.UTF8, true);
                    return new ApkRange(file, DataStart(reader), Length);
                }
                catch { file.Dispose(); throw; }
            }

            private long DataStart(BinaryReader reader)
            {
                var file = reader.BaseStream;
                file.Position = Header;
                if (reader.ReadUInt32() != 0x04034b50) throw new InvalidDataException();
                file.Position += 2;
                if ((reader.ReadUInt16() & 1) != 0 || reader.ReadUInt16() != Method) throw new InvalidDataException();
                file.Position += 16;
                int nameSize = reader.ReadUInt16(), extra = reader.ReadUInt16();
                if (Encoding.UTF8.GetString(reader.ReadBytes(nameSize)) != Name) throw new InvalidDataException();
                long start = file.Position + extra;
                if (start + Length > Directory) throw new InvalidDataException();
                return start;
            }

            internal bool IsRuntimeMedia(BinaryReader reader)
            {
                if (Method != 0 || Length < 8) return false;
                reader.BaseStream.Position = DataStart(reader);
                return PackPaths.HasRuntimeMediaSignature(reader.ReadBytes(8));
            }
        }

        internal static ApkPackSource FromUri(string root)
        {
            if (!root.StartsWith("jar:file:", StringComparison.OrdinalIgnoreCase)) return null;
            int split = root.IndexOf("!/", StringComparison.Ordinal);
            if (split < 0) throw new ArgumentException("Invalid APK URI.");
            var file = new Uri(root.Substring(4, split - 4), UriKind.Absolute);
            string prefix = Uri.UnescapeDataString(root.Substring(split + 2)).TrimEnd('/');
            if (!file.IsFile || !PackPaths.IsSafeRelativePath(prefix) ||
                !(prefix == "assets" || prefix.StartsWith("assets/", StringComparison.Ordinal)))
                throw new ArgumentException("Invalid APK asset directory.");
            return new ApkPackSource(file.LocalPath, prefix + "/");
        }

        private ApkPackSource(string path, string prefix)
        {
            using var file = File.OpenRead(path);
            using var reader = new BinaryReader(file);
            // Android APK signing uses the classic ZIP directory, including an optional comment.
            if (file.Length < 22) throw new InvalidDataException("Missing APK directory.");
            int tailSize = 22;
            file.Position = file.Length - tailSize;
            byte[] tail = reader.ReadBytes(tailSize);
            if (BitConverter.ToUInt32(tail, 0) != 0x06054b50 || BitConverter.ToUInt16(tail, 20) != 0)
            {
                tailSize = (int)Math.Min(file.Length, 65535 + 22);
                file.Position = file.Length - tailSize;
                tail = reader.ReadBytes(tailSize);
            }
            int end = tail.Length - 22;
            while (end >= 0 && (BitConverter.ToUInt32(tail, end) != 0x06054b50 ||
                BitConverter.ToUInt16(tail, end + 20) != tail.Length - end - 22)) --end;
            if (end < 0 || BitConverter.ToUInt32(tail, end + 4) != 0) throw new InvalidDataException("Invalid APK directory.");
            int count = BitConverter.ToUInt16(tail, end + 10);
            long directory = BitConverter.ToUInt32(tail, end + 16);
            long limit = file.Length - tailSize + end;
            if (limit >= 20)
            {
                file.Position = limit - 20;
                if (reader.ReadUInt32() == 0x07064b50)
                    throw new InvalidDataException("ZIP64 APKs are not supported.");
            }
            if (BitConverter.ToUInt16(tail, end + 8) != count ||
                directory + BitConverter.ToUInt32(tail, end + 12) != limit) throw new InvalidDataException();
            file.Position = directory;
            for (int i = 0; i < count; ++i)
            {
                if (reader.ReadUInt32() != 0x02014b50) throw new InvalidDataException();
                file.Position += 4;
                ushort flags = reader.ReadUInt16(), method = reader.ReadUInt16();
                file.Position += 8;
                uint compressed = reader.ReadUInt32(), length = reader.ReadUInt32();
                int nameSize = reader.ReadUInt16(), extra = reader.ReadUInt16(), comment = reader.ReadUInt16();
                file.Position += 8;
                uint header = reader.ReadUInt32();
                string name = Encoding.UTF8.GetString(reader.ReadBytes(nameSize));
                file.Position += extra + comment;
                if (file.Position > limit) throw new InvalidDataException();
                if (!name.StartsWith(prefix, StringComparison.Ordinal) || name.EndsWith("/", StringComparison.Ordinal)) continue;
                string relative = name.Substring(prefix.Length);
                if (!PackPaths.IsSafeRelativePath(relative) || (flags & 1) != 0 || (method == 0 && compressed != length))
                    throw new InvalidDataException();
                var entry = new Entry { Path = path, Name = name, Method = method,
                    Length = length, Header = header, Directory = directory };
                entries.Add(relative, entry);
            }
            if (file.Position != limit) throw new InvalidDataException();
            foreach (var asset in entries)
            {
                string relative = asset.Key;
                if (!relative.StartsWith("Media/", StringComparison.Ordinal)) continue;
                int fileName = relative.LastIndexOf('/') + 1;
                string id = PackPaths.MediaFileId(relative.Substring(fileName));
                if (id == null) continue;
                string key = relative.Substring(0, fileName) + id;
                if (relative.EndsWith(".meta", StringComparison.OrdinalIgnoreCase) && !asset.Value.IsRuntimeMedia(reader)) continue;
                media[key] = media.ContainsKey(key) ? null : asset.Value;
            }
        }

        internal Entry Find(string relative) => entries.TryGetValue(relative, out var entry) ? entry : null;

        internal VnResult FindMedia(VnObjectId id, string language, out Entry entry)
        {
            string key = string.IsNullOrEmpty(language) ? "Media/" + id : "Media/" + language + "/" + id;
            if (!media.TryGetValue(key, out entry)) return VnResult.VN_CONTENT_NOT_LOADED;
            return entry == null ? VnResult.VN_BAD_PACK : VnResult.VN_OK;
        }

        private static readonly VnResolveMediaSourceFn ResolveFn = Resolve;
        private static readonly VnByteSourceReleaseFn ReleaseFn = Release;

        internal VnResult Register()
        {
            var handle = GCHandle.Alloc(this);
            try
            {
                var desc = new VnMediaSourceResolverV1 {
                    structSize = (uint)Marshal.SizeOf<VnMediaSourceResolverV1>(), userData = GCHandle.ToIntPtr(handle),
                    resolve = Marshal.GetFunctionPointerForDelegate(ResolveFn), release = Marshal.GetFunctionPointerForDelegate(ReleaseFn)
                };
                var result = HarkenNative.Vn_SetMediaSourceResolverV1(desc);
                if (result == VnResult.VN_OK) handle = default;
                return result;
            }
            finally { if (handle.IsAllocated) handle.Free(); }
        }

        [AOT.MonoPInvokeCallback(typeof(VnResolveMediaSourceFn))]
        private static VnResult Resolve(IntPtr context, VnObjectId id, IntPtr language, IntPtr output)
        {
            try
            {
                string lang = Utf8.Decode(language);
                var apk = (ApkPackSource)GCHandle.FromIntPtr(context).Target;
                var result = apk.FindMedia(id, lang, out var entry);
                if (result != VnResult.VN_OK) return result;
                if (entry.Method != 0) return VnResult.VN_BAD_STREAM_FILE;
                if (output != IntPtr.Zero)
                {
                    using var range = entry.Open();
                    Marshal.StructureToPtr(range.Descriptor, output, false);
                    range.Transfer();
                }
                return VnResult.VN_OK;
            }
            catch { return VnResult.VN_PACK_PROVIDER_FAILED; }
        }

        [AOT.MonoPInvokeCallback(typeof(VnByteSourceReleaseFn))]
        private static void Release(IntPtr context) => GCHandle.FromIntPtr(context).Free();
    }

    internal sealed unsafe class ApkRange : IDisposable
    {
        private readonly FileStream file;
        private readonly Stack<FileStream> idleReaders = new Stack<FileStream>();
        private readonly long start, length;
        private GCHandle handle;
        private bool transferred;
        internal readonly VnByteSourceDescV1 Descriptor;
        private static readonly VnByteSourceReadAtFn ReadFn = Read;
        private static readonly VnByteSourceReleaseFn ReleaseFn = Release;

        internal ApkRange(FileStream file, long start, long length)
        {
            this.file = file;
            idleReaders.Push(file);
            this.start = start;
            this.length = length;
            Descriptor = new VnByteSourceDescV1 { structSize = (uint)sizeof(VnByteSourceDescV1),
                byteLength = (ulong)length, readAt = Marshal.GetFunctionPointerForDelegate(ReadFn),
                release = Marshal.GetFunctionPointerForDelegate(ReleaseFn) };
            handle = GCHandle.Alloc(this);
            Descriptor.userData = GCHandle.ToIntPtr(handle);
        }

        internal void Transfer() => transferred = true;
        public void Dispose() { if (!transferred) Close(); }
        private void Close()
        {
            foreach (var reader in idleReaders) reader.Dispose();
            handle.Free();
        }

        internal byte[] ReadInit(bool wrapped)
        {
            file.Position = start;
            if (length > int.MaxValue || (wrapped && length > PackStorage.MaxGzipMemberBytes))
                throw new InvalidDataException("Init exceeds the Pack input limit.");
            byte[] bytes = PackStorage.ReadExactly(file, (int)length);
            return wrapped ? PackStorage.CaptureBinary(bytes) : bytes;
        }

        internal byte[] Prefix()
        {
            file.Position = start;
            return PackStorage.ReadExactly(file, (int)Math.Min(8, length));
        }

        [AOT.MonoPInvokeCallback(typeof(VnByteSourceReleaseFn))]
        private static void Release(IntPtr context) => ((ApkRange)GCHandle.FromIntPtr(context).Target).Close();

#if UNITY_2020_3
        [ThreadStatic] private static byte[] readBuffer;
#endif

        [AOT.MonoPInvokeCallback(typeof(VnByteSourceReadAtFn))]
        private static int Read(IntPtr context, ulong offset, IntPtr destination, uint count, IntPtr written, IntPtr cancellation)
        {
            try
            {
                *(uint*)written = 0;
                var range = (ApkRange)GCHandle.FromIntPtr(context).Target;
                if (offset > (ulong)range.length) return VnConstants.VN_BYTE_READ_IO_ERROR;
                var view = (VnReadCancellationViewV1*)cancellation;
                var query = Marshal.GetDelegateForFunctionPointer<VnReadIsCancelledFn>(view->isCancelled);
                if (query(view->context) != 0) return VnConstants.VN_BYTE_READ_CANCELLED;
                FileStream reader;
                lock (range.idleReaders)
                    reader = range.idleReaders.Count == 0 ? null : range.idleReaders.Pop();
                reader ??= File.OpenRead(range.file.Name);
                try
                {
                    if (query(view->context) != 0) return VnConstants.VN_BYTE_READ_CANCELLED;
                    reader.Position = range.start + (long)offset;
                    int size = (int)Math.Min(65536UL, Math.Min(count, (ulong)range.length - offset));
#if UNITY_2020_3
                    byte[] buffer = readBuffer ??= new byte[65536];
                    int read = reader.Read(buffer, 0, size);
                    Marshal.Copy(buffer, 0, destination, read);
#else
                    int read = reader.Read(new Span<byte>((void*)destination, size));
#endif
                    if (query(view->context) != 0) return VnConstants.VN_BYTE_READ_CANCELLED;
                    *(uint*)written = (uint)read;
                    return VnConstants.VN_BYTE_READ_OK;
                }
                finally { lock (range.idleReaders) range.idleReaders.Push(reader); }
            }
            catch { return VnConstants.VN_BYTE_READ_IO_ERROR; }
        }
    }
}
