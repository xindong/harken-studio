using System;
using System.IO;

namespace Harken
{
    internal sealed class PackMetadataInput
    {
        internal byte[] Bytes;
        internal byte[] Json;
        internal string PlainFilePath;
        internal ApkPackSource.Entry ApkEntry;
        internal string ContainmentRoot;
        internal PackMetadata Names;
        internal VnPackInspectReportV1 Facts;
        internal long FileLength;
        internal long ByteCount => Bytes?.LongLength ?? FileLength;
        internal ulong RetainedResidentBytes => Selection == null ? 0 : (ulong)Bytes.Length + (ulong)Json.Length;
        internal ulong SourceRevision;
        internal PackDirectorySource.ResidentSelection Selection;
    }

    // Only this source knows about filesystem publication. Sessions consume owned snapshots.
    internal sealed partial class PackDirectorySource
    {
        internal readonly string Root;
        internal readonly string Language;
        private readonly ulong inputBudget;
        internal bool IsResidentDirectory => resident;

        internal PackDirectorySource(string root, string language, bool? residentLayout = null, ulong inputBudget = 0)
        {
            this.inputBudget = inputBudget;
            Root = Path.GetFullPath(root);
            Language = language ?? string.Empty;
            resident = residentLayout ?? File.Exists(Path.Combine(Root, "Init.hrp"));
        }

        internal PackDirectorySource ForLanguage(string language) => new PackDirectorySource(Root, language, resident, inputBudget);

        internal static bool ValidLanguage(string value)
        {
            if (string.IsNullOrEmpty(value)) return true;
            if (value == "." || value == ".." || value.Trim() != value) return false;
            foreach (char c in value)
                if (c < 32 || "/\\:*?\"<>|".IndexOf(c) >= 0) return false;
            return true;
        }

        internal VnResult Capture(string name, VnObjectId project, byte[] init, out PackMetadataInput input, ulong retained = 0)
        {
            input = null;
            if ((name != null && (!PackMetadata.IsName(name) || name == "Init")) || !ValidLanguage(Language))
                return VnResult.VN_INVALID_ARG;
            try
            {
                if (resident) return CaptureResident(name, project, init, retained, out input);
                string scope = name == null ? string.Empty : Language;
                bool metadataOnly = name != null && HarkenEngine.TryGetAbi(out var abi) && abi.IsAtLeast(1, 9);
                VnResult result = CapturePair(name ?? "Init", scope, metadataOnly, out byte[] bytes, out byte[] json,
                    out string plainPath, out long length);
                bool fallback = name != null && scope.Length != 0 && result == VnResult.VN_CONTENT_NOT_LOADED;
                if (fallback)
                {
                    result = CapturePair(name, string.Empty, metadataOnly, out bytes, out json, out plainPath, out length);
                    scope = string.Empty;
                    // The original absence is part of the same source decision.
                    if (!PairStillMissing(name, Language)) return VnResult.VN_PACK_STALE_REVISION;
                }
                if (result != VnResult.VN_OK) return result;
                result = PackMetadata.Parse(json, bytes, name, scope, project, out PackMetadata names);
                if (result != VnResult.VN_OK) return result;
                bool inspectPath = metadataOnly && plainPath != null;
                result = PackMetadataNative.Inspect(inspectPath ? null : bytes, init, names,
                    out VnPackInspectReportV1 facts, out _, out _, false, inspectPath ? plainPath : null, length, Root);
                if (result != VnResult.VN_OK) return result;
                names.ProjectId = facts.projectId;
                input = new PackMetadataInput { Bytes = inspectPath ? null : bytes, FileLength = length, Json = json, Names = names, Facts = facts,
                    PlainFilePath = plainPath, ContainmentRoot = Root };
                return VnResult.VN_OK;
            }
            catch (OutOfMemoryException) { return resident ? VnResult.VN_PACK_RESIDENT_CAPACITY : VnResult.VN_DEVICE_ERROR; }
            catch (PackStorage.InvalidMember) { return VnResult.VN_BAD_PACK; }
            catch (IOException) { return VnResult.VN_PACK_PROVIDER_FAILED; }
            catch (UnauthorizedAccessException) { return VnResult.VN_PACK_PROVIDER_FAILED; }
            catch (ArgumentException) { return VnResult.VN_INVALID_ARG; }
        }

        private string PathFor(string name, string language, string suffix)
        {
            string directory = language.Length == 0 ? Root : Path.Combine(Root, language);
            if (language.Length != 0 && Exists(directory) &&
                (File.GetAttributes(directory) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("A Pack language directory must not redirect outside its source.");
            return Path.Combine(directory, name + suffix);
        }

        private static bool Exists(string path)
        {
            try { File.GetAttributes(path); return true; }
            catch (FileNotFoundException) { return false; }
            catch (DirectoryNotFoundException) { return false; }
        }

        private static FileStream Open(string path)
        {
            try
            {
                if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("A Pack input must be a regular source file.");
                return new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            }
            catch (FileNotFoundException) { return null; }
            catch (DirectoryNotFoundException) { return null; }
        }

        private bool PairStillMissing(string name, string language)
        {
            using (FileStream bytes = Open(PathFor(name, language, ".bytes")))
            using (FileStream json = Open(PathFor(name, language, ".json")))
                return bytes == null && json == null;
        }

        private VnResult CapturePair(string name, string language, bool metadataOnly, out byte[] bytes, out byte[] json, out string plainPath, out long length)
        {
            bytes = json = null;
            length = 0;
            plainPath = null;
            string bytesPath = PathFor(name, language, ".bytes"), jsonPath = PathFor(name, language, ".json");
            using (FileStream binary = Open(bytesPath))
            using (FileStream metadata = Open(jsonPath))
            {
                if (binary == null && metadata == null) return VnResult.VN_CONTENT_NOT_LOADED;
                if (binary == null || metadata == null) return VnResult.VN_BAD_PACK;
                length = binary.Length;
                bytes = PackStorage.ReadBinary(binary, out bool compressed, metadataOnly);
                if (!compressed) plainPath = bytesPath;
                json = PackStorage.ReadPlain(metadata);
            }
            return VnResult.VN_OK;
        }
    }
}
