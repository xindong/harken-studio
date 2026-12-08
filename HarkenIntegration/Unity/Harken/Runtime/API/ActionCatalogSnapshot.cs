using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Security.Cryptography;

namespace Harken
{
    // Browsing facts do not install names or retain every Action's media payload.
    internal sealed class ActionCatalogSnapshot
    {
        internal sealed class Entry
        {
            internal PackMetadataInput Input;
            internal byte[] Digest;
            internal long ByteCount;
            internal ulong?[] ExternalMedia = Array.Empty<ulong?>();
            internal ulong MediaRevision;
            internal VnPackOccurrenceFactV1[] Occurrences;
            internal VnPackMediaFactV1[] Media;
            internal string Path => (Input.Names.Language.Length == 0 ? "" : Input.Names.Language + "/") + Input.Names.Name;
        }

        internal readonly Dictionary<string, Entry> Actions = new Dictionary<string, Entry>(StringComparer.Ordinal);
        internal readonly Dictionary<ulong, string> Names = new Dictionary<ulong, string>();
        internal PackMetadataInput Init;
        internal PackSource Source;
        internal ActionCatalog Catalog;
        private PackSource origin;
        private byte[] initDigest;

        internal static VnResult Capture(PackSource source, IEnumerable<string> candidates,
            out ActionCatalogSnapshot snapshot, out string diagnostic)
        {
            snapshot = null;
            diagnostic = "A synchronous Pack source and Action candidates are required.";
            if (source == null || candidates == null || source.IsAsync) return VnResult.VN_INVALID_ARG;
            try
            {
                var next = new ActionCatalogSnapshot { origin = source };
                VnResult result = source.Capture(null, default, null, out next.Init);
                if (result != VnResult.VN_OK) { diagnostic = "Init: " + result; return result; }
                next.initDigest = Hash(next.Init.Bytes);
                var roots = new HashSet<VnObjectId>();
                var mediaFiles = new ExternalMediaRevisions();
                foreach (string name in candidates.Distinct(StringComparer.Ordinal).OrderBy(n => n, StringComparer.Ordinal))
                {
                    if (!PackMetadata.IsName(name) || name == "Init")
                    { diagnostic = "Invalid Action candidate: " + name; return VnResult.VN_INVALID_ARG; }
                    result = source.Capture(name, next.Init.Facts.projectId, next.Init.Bytes, out PackMetadataInput input);
                    if (result != VnResult.VN_OK) { diagnostic = name + ": " + result; return result; }
                    using var apk = input.ApkEntry?.Open();
                    result = PackMetadataNative.Inspect(input.Bytes, next.Init.Bytes, input.Names,
                        out var detail, out var occurrences, out var media, true,
                        input.Bytes == null ? input.PlainFilePath : null, input.ByteCount, input.ContainmentRoot, apk);
                    if (result == VnResult.VN_OK && detail.contentHash != input.Facts.contentHash)
                        result = VnResult.VN_PACK_STALE_REVISION;
                    if (result != VnResult.VN_OK) { diagnostic = name + ": " + result; return result; }
                    if (input.Facts.packStableId == next.Init.Facts.packStableId ||
                        next.Names.ContainsKey(input.Facts.packStableId) || !roots.Add(input.Names.RootId))
                    { diagnostic = "Duplicate Pack or Action identity: " + name; return VnResult.VN_BAD_PACK; }
                    var entry = new Entry { Input = input, ByteCount = input.ByteCount,
                        Digest = input.Bytes == null ? null : Hash(input.Bytes), Occurrences = occurrences, Media = media };
                    if (input.ContainmentRoot != null && media.Any(row => row.sampleRate == 0) &&
                        HarkenEngine.TryGetAbi(out var abi) && abi.IsAtLeast(2, 0))
                    {
                        result = CaptureExternalMedia(input, mediaFiles, out entry.ExternalMedia);
                        if (result != VnResult.VN_OK) { diagnostic = name + ": " + result; return result; }
                    }
                    input.Bytes = null;
                    next.Actions.Add(name, entry);
                    next.Names.Add(input.Facts.packStableId, name);
                }
                next.Catalog = new ActionCatalog(next.Init.Facts.projectId.ToString(), source.Language,
                    next.Init.Facts.packStableId, next.Actions.Select(row => new ActionCatalogEntry(
                        row.Key, row.Value.Input.Names.RootId, row.Value.Input.Facts.packStableId)).ToArray());
                next.Source = PackSource.FromSnapshot(source.Language, next.Read, input => next.origin.Validate(input));
                snapshot = next;
                diagnostic = string.Empty;
                return VnResult.VN_OK;
            }
            catch (OutOfMemoryException) { diagnostic = "Catalog capacity exceeded."; return VnResult.VN_DEVICE_ERROR; }
            catch (Exception ex) { diagnostic = ex.Message; return VnResult.VN_PACK_PROVIDER_FAILED; }
        }

        private PackMetadataCapture Read(string name, VnObjectId project, byte[] init)
        {
            if (name == null)
            {
                VnResult initResult = origin.Capture(null, default, null, out PackMetadataInput fresh);
                if (initResult != VnResult.VN_OK) return new PackMetadataCapture(initResult);
                return Equal(initDigest, Hash(fresh.Bytes)) && SameNames(Init.Names, fresh.Names)
                    ? new PackMetadataCapture(VnResult.VN_OK, fresh)
                    : new PackMetadataCapture(VnResult.VN_PACK_STALE_REVISION);
            }
            if (!Actions.TryGetValue(name, out Entry expected)) return new PackMetadataCapture(VnResult.VN_UNKNOWN_ID);
            VnResult result = origin.Capture(name, project, init, out PackMetadataInput input);
            if (result != VnResult.VN_OK) return new PackMetadataCapture(result);
            if (!SameContent(expected, input.ByteCount, input.Facts.contentHash,
                    input.Bytes == null ? null : Hash(input.Bytes)) || !SameNames(expected.Input.Names, input.Names))
                return new PackMetadataCapture(VnResult.VN_PACK_STALE_REVISION);
            return new PackMetadataCapture(VnResult.VN_OK, input);
        }

        // Existing sessions retain this snapshot and consult the refreshed equivalent reader.
        internal void RefreshOrigin(ActionCatalogSnapshot equivalent)
        {
            origin = equivalent.origin;
            foreach (var pair in Actions)
            {
                var next = equivalent.Actions[pair.Key].ExternalMedia;
                if (pair.Value.ExternalMedia.SequenceEqual(next)) continue;
                pair.Value.ExternalMedia = next;
                ++pair.Value.MediaRevision;
            }
        }

        private static unsafe VnResult CaptureExternalMedia(PackMetadataInput input,
            ExternalMediaRevisions files, out ulong?[] revisions)
        {
            revisions = Array.Empty<ulong?>();
            byte[] path = input.Bytes == null ? Encoding.UTF8.GetBytes(input.PlainFilePath + "\0") : null;
            fixed (byte* pathPtr = path, packPtr = input.Bytes)
            {
                var desc = new VnPackExternalMediaInspectDescV1 {
                    structSize = (uint)sizeof(VnPackExternalMediaInspectDescV1), utf8Path = (IntPtr)pathPtr,
                    maxMetadataBytes = ulong.MaxValue,
                    pack = packPtr == null ? default : new VnPackByteSpan {
                        structSize = (uint)sizeof(VnPackByteSpan), bytes = (IntPtr)packPtr, byteCount = (ulong)input.ByteCount }
                };
                var report = new VnPackExternalMediaInspectReportV1 { structSize = (uint)sizeof(VnPackExternalMediaInspectReportV1) };
                VnResult result = HarkenNative.Vn_InspectPackExternalMediaV1(desc, ref report);
                if (result != VnResult.VN_OK || report.rowCount == 0) return result;
                var rows = new VnPackExternalMediaRowV1[report.rowCount];
                var languages = new byte[report.languageBytes];
                fixed (VnPackExternalMediaRowV1* rowPtr = rows)
                fixed (byte* languagePtr = languages)
                {
                    desc.rows = (IntPtr)rowPtr;
                    desc.rowCapacity = report.rowCount;
                    desc.languages = (IntPtr)languagePtr;
                    desc.languageCapacity = report.languageBytes;
                    result = HarkenNative.Vn_InspectPackExternalMediaV1(desc, ref report);
                }
                if (result != VnResult.VN_OK) return result;
                revisions = new ulong?[report.rowCount];
                for (int i = 0; i < revisions.Length; ++i)
                {
                    var row = rows[i];
                    string language = Encoding.UTF8.GetString(languages, (int)row.languageOffset, (int)row.languageBytes);
                    if (!PackDirectorySource.ValidLanguage(language)) return VnResult.VN_BAD_PACK;
                    result = files.Read(input.ContainmentRoot, row.mediaId, language, out revisions[i]);
                    if (result != VnResult.VN_OK) return result;
                }
                return VnResult.VN_OK;
            }
        }

        private sealed class ExternalMediaRevisions
        {
            private readonly Dictionary<string, ILookup<string, FileInfo>> directories = new Dictionary<string, ILookup<string, FileInfo>>(StringComparer.Ordinal);
            private readonly Dictionary<string, ulong?> revisions = new Dictionary<string, ulong?>(StringComparer.Ordinal);

            internal VnResult Read(string platform, VnObjectId id, string language, out ulong? revision)
            {
                revision = null;
                var root = new DirectoryInfo(Path.Combine(platform, "Media"));
                var directory = language.Length == 0 ? root : new DirectoryInfo(Path.Combine(root.FullName, language));
                if (!directories.TryGetValue(directory.FullName, out var paths))
                {
                    IEnumerable<FileInfo> files = Enumerable.Empty<FileInfo>();
                    try
                    {
                        if (PackPaths.IsMediaDirectory(root))
                            files = PackPaths.MediaFiles(directory).ToArray();
                    }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                    paths = files.ToLookup(file => Path.GetFileNameWithoutExtension(file.Name), StringComparer.Ordinal);
                    directories.Add(directory.FullName, paths);
                }
                int candidates = 0;
                foreach (var file in paths[id.ToString()])
                {
                    ++candidates;
                    if (!revisions.TryGetValue(file.FullName, out var current))
                        revisions[file.FullName] = current = ReadMediaRevision(file.FullName, language.Length != 0);
                    if (!current.HasValue) continue;
                    if (revision.HasValue) return VnResult.VN_BAD_PACK;
                    revision = current;
                }
                return candidates > 1 && !revision.HasValue ? VnResult.VN_BAD_PACK : VnResult.VN_OK;
            }
        }

        private static unsafe ulong? ReadMediaRevision(string file, bool localized)
        {
            try
            {
                if (localized && (File.GetAttributes(Path.GetDirectoryName(file)) & FileAttributes.ReparsePoint) != 0)
                    return null;
                if ((File.GetAttributes(file) & FileAttributes.ReparsePoint) != 0) return null;
                fixed (byte* path = Encoding.UTF8.GetBytes(file + "\0"))
                    return HarkenNative.Vn_InspectMediaFileRevisionV1(path, ulong.MaxValue, out ulong revision)
                        == VnResult.VN_OK ? revision : (ulong?)null;
            }
            catch (IOException) { return null; }
            catch (UnauthorizedAccessException) { return null; }
        }

        internal bool SameExecution(ActionCatalogSnapshot other)
        {
            if (other == null || Source.Language != other.Source.Language || !Equal(initDigest, other.initDigest) ||
                !SameNames(Init.Names, other.Init.Names) || Actions.Count != other.Actions.Count) return false;
            foreach (var row in Actions)
                if (!other.Actions.TryGetValue(row.Key, out Entry entry) ||
                    !SameContent(row.Value, entry.ByteCount, entry.Input.Facts.contentHash, entry.Digest) ||
                    !SameNames(row.Value.Input.Names, entry.Input.Names)) return false;
            return true;
        }

        private static bool SameNames(PackMetadata a, PackMetadata b)
        {
            if (a.ProjectId != b.ProjectId || a.RootId != b.RootId || a.Name != b.Name || a.Language != b.Language ||
                a.Variables.Length != b.Variables.Length || a.Labels.Length != b.Labels.Length) return false;
            for (int i = 0; i < a.Variables.Length; ++i)
                if (a.Variables[i].Id != b.Variables[i].Id || a.Variables[i].Name != b.Variables[i].Name) return false;
            for (int i = 0; i < a.Labels.Length; ++i)
                if (a.Labels[i].Id != b.Labels[i].Id || a.Labels[i].VariableId != b.Labels[i].VariableId ||
                    a.Labels[i].Name != b.Labels[i].Name) return false;
            return true;
        }

        private static bool SameContent(Entry entry, long length, ulong contentHash, byte[] digest) =>
            entry.ByteCount == length && entry.Input.Facts.contentHash == contentHash &&
            (entry.Digest == null || digest == null || Equal(entry.Digest, digest));

        private static byte[] Hash(byte[] bytes) { using (var hash = SHA256.Create()) return hash.ComputeHash(bytes); }
        private static bool Equal(byte[] a, byte[] b) => a.SequenceEqual(b);
    }
}
