using System;
using System.Threading;
using System.Threading.Tasks;

namespace Harken
{
    /// <summary>
    /// One explicitly selected platform source. Paths use '/' and are relative to that source.
    /// A reader returns null only for a missing file and throws for a read failure. Readers without
    /// a revision callback must expose an immutable publication for the lifetime of the source.
    /// Mutable sources must advance their revision before making changed bytes visible, and never
    /// reuse a revision. A publication in progress must throw from the revision callback.
    /// </summary>
    public sealed class PackSource
    {
        private readonly Func<string, byte[]> reader;
        private readonly Func<string, CancellationToken, Task<byte[]>> asyncReader;
        private readonly Func<ulong> revision;
        private readonly PackDirectorySource directory;
        internal readonly ApkPackSource Apk;
        private readonly PackArchive archive;
        private readonly Func<string, VnObjectId, byte[], PackMetadataCapture> snapshot;
        private readonly Func<PackMetadataInput, VnResult> snapshotValidation;
        public string Language { get; }
        public bool IsAsync => asyncReader != null;
        internal bool IsDirectory => directory != null;
        internal bool IsResidentDirectory => directory?.IsResidentDirectory == true;
        internal string Root => directory?.Root ?? archive?.Root ?? string.Empty;

        private PackSource(string language, Func<string, byte[]> reader = null,
            Func<string, CancellationToken, Task<byte[]>> asyncReader = null,
            Func<ulong> revision = null, PackDirectorySource directory = null,
            Func<string, VnObjectId, byte[], PackMetadataCapture> snapshot = null,
            Func<PackMetadataInput, VnResult> snapshotValidation = null, PackArchive archive = null, ApkPackSource apk = null)
        {
            if (!PackDirectorySource.ValidLanguage(language)) throw new ArgumentException("Invalid Pack language.", nameof(language));
            Language = language ?? string.Empty;
            this.reader = reader;
            this.asyncReader = asyncReader;
            this.revision = revision;
            this.directory = directory;
            this.archive = archive;
            Apk = apk;
            this.snapshot = snapshot;
            this.snapshotValidation = snapshotValidation;
        }

        internal static PackSource FromApk(ApkPackSource apk, Func<string, CancellationToken, Task<byte[]>> reader, string language)
            => new PackSource(language, asyncReader: reader, apk: apk);

        internal static PackSource FromArchive(PackArchive archive, string language)
            => new PackSource(language, archive: archive);

        internal static PackSource FromSnapshot(string language,
            Func<string, VnObjectId, byte[], PackMetadataCapture> capture, Func<PackMetadataInput, VnResult> validate)
            => new PackSource(language, snapshot: capture, snapshotValidation: validate);

        public static PackSource FromDirectory(string platformDirectory, string language = null)
            => new PackSource(language, directory: new PackDirectorySource(platformDirectory, language));

        public static PackSource FromReader(Func<string, byte[]> reader, string language = null,
            Func<ulong> revision = null)
            => new PackSource(language, reader: reader ?? throw new ArgumentNullException(nameof(reader)), revision: revision);

        /// <summary>The reader is invoked on the caller's control thread, including after awaits.</summary>
        public static PackSource FromAsyncReader(Func<string, CancellationToken, Task<byte[]>> reader,
            string language = null, Func<ulong> revision = null)
            => new PackSource(language, asyncReader: reader ?? throw new ArgumentNullException(nameof(reader)), revision: revision);

        internal PackSource WithResidentInputBudget(ulong budget) => IsResidentDirectory && budget != 0
            ? new PackSource(Language, directory: new PackDirectorySource(Root, Language, true, budget))
            : this;

        internal PackSource ForLanguage(string language)
        {
            if (snapshot != null) return null;
            return new PackSource(language, reader, asyncReader, revision,
                directory?.ForLanguage(language), archive: archive, apk: Apk);
        }

        internal static bool HasControlContext => SynchronizationContext.Current != null &&
            SynchronizationContext.Current.GetType() != typeof(SynchronizationContext);

        internal VnResult Capture(string name, VnObjectId project, byte[] init, out PackMetadataInput input, ulong retained = 0)
        {
            input = null;
            if (IsAsync) return VnResult.VN_CAPABILITY_UNAVAILABLE;
            if (snapshot != null)
            {
                PackMetadataCapture frozen = snapshot(name, project, init);
                input = frozen.Input;
                return frozen.Result;
            }
            if (directory != null) return directory.Capture(name, project, init, out input, retained);
            // The synchronous reader completes without scheduling a continuation.
            var captured = CaptureAsync(name, project, init, CancellationToken.None).GetAwaiter().GetResult();
            input = captured.Input;
            return captured.Result;
        }

        internal VnResult LockPublication(PackDirectorySource.ResidentSelection init, System.Collections.Generic.ICollection<PackMetadataInput> changes,
            out PackDirectorySource.ResidentGuards guards)
        {
            guards = null;
            return directory != null ? directory.LockPublication(init, changes, out guards) : VnResult.VN_OK;
        }

        internal VnResult Validate(PackMetadataInput input)
        {
            if (snapshotValidation != null) return snapshotValidation(input);
            try
            {
                return revision == null || revision() == input.SourceRevision
                    ? VnResult.VN_OK : VnResult.VN_PACK_STALE_REVISION;
            }
            catch { return VnResult.VN_PACK_PROVIDER_FAILED; }
        }

        private ulong ReadRevision(Action<bool> readPhase)
        {
            readPhase?.Invoke(true);
            try { return revision?.Invoke() ?? 0; }
            finally { readPhase?.Invoke(false); }
        }

        private async Task<byte[]> Read(string path, CancellationToken cancellation, Action<bool> readPhase)
        {
            cancellation.ThrowIfCancellationRequested();
            if (archive != null) return archive.Read(path);
            Task<byte[]> pending = null;
            byte[] bytes = null;
            readPhase?.Invoke(true);
            try
            {
                if (asyncReader == null) bytes = reader(path);
                else pending = asyncReader(path, cancellation);
            }
            finally { readPhase?.Invoke(false); }
            if (asyncReader != null) bytes = await AwaitRead(pending, cancellation);
            cancellation.ThrowIfCancellationRequested();
            if (bytes == null) return null;
            return path.EndsWith(".bytes", StringComparison.Ordinal)
                ? PackStorage.CaptureBinary(bytes) : (byte[])bytes.Clone();
        }

        private static async Task<byte[]> AwaitRead(Task<byte[]> pending, CancellationToken cancellation)
        {
            if (pending.IsCompleted || !cancellation.CanBeCanceled) return await pending;
            var cancelled = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            using (cancellation.Register(() => cancelled.TrySetResult(true)))
            {
                await Task.WhenAny(pending, cancelled.Task);
                if (cancellation.IsCancellationRequested)
                {
                    _ = ObserveLateRead(pending);
                    cancellation.ThrowIfCancellationRequested();
                }
                return await pending;
            }
        }

        private static async Task ObserveLateRead(Task<byte[]> pending)
        {
            // A provider may ignore cancellation or fail after the managed request has ended.
            try { await pending.ConfigureAwait(false); } catch { }
        }

        internal async Task<PackMetadataCapture> CaptureAsync(string name, VnObjectId project,
            byte[] init, CancellationToken cancellation, Action<bool> readPhase = null, ulong retained = 0)
        {
            if (name != null && (!PackMetadata.IsName(name) || name == "Init"))
                return new PackMetadataCapture(VnResult.VN_INVALID_ARG);
            try
            {
                cancellation.ThrowIfCancellationRequested();
                if (snapshot != null) return snapshot(name, project, init);
                if (directory != null)
                {
                    VnResult result = directory.Capture(name, project, init, out PackMetadataInput file, retained);
                    return new PackMetadataCapture(result, file);
                }
                ulong version = ReadRevision(readPhase);
                string scope = name == null ? string.Empty : Language;
                string basename = name ?? "Init";
                string prefix = scope.Length == 0 ? string.Empty : scope + "/";
                if (Apk != null && (!HarkenEngine.TryGetAbi(out var abi) || abi.minor < 11))
                    return new PackMetadataCapture(VnResult.VN_CAPABILITY_UNAVAILABLE);
                if (Apk != null && scope.Length != 0 && Apk.Find(prefix + basename + ".bytes") == null &&
                    Apk.Find(prefix + basename + ".json") == null) { prefix = scope = string.Empty; }
                var entry = Apk?.Find(prefix + basename + ".bytes");
                if (Apk != null)
                {
                    bool hasMetadata = Apk.Find(prefix + basename + ".json") != null;
                    if (entry == null && !hasMetadata) return new PackMetadataCapture(VnResult.VN_CONTENT_NOT_LOADED);
                    if (entry == null || !hasMetadata) return new PackMetadataCapture(VnResult.VN_BAD_PACK);
                }
                using var range = entry?.Method == 0 ? entry.Open() : null;
                byte[] bytes = range?.Prefix();
                bool positional = bytes != null && bytes.Length >= 2 && !(bytes[0] == 0x1f && bytes[1] == 0x8b);
                if (range != null && name == null)
                    bytes = range.ReadInit(!positional);
                else if (!positional)
                    bytes = await Read(prefix + basename + ".bytes", cancellation, readPhase);
                byte[] json = await Read(prefix + basename + ".json", cancellation, readPhase);
                if (Apk == null && bytes == null && json == null && scope.Length != 0)
                {
                    scope = string.Empty;
                    bytes = await Read(basename + ".bytes", cancellation, readPhase);
                    json = await Read(basename + ".json", cancellation, readPhase);
                }
                if (revision != null && ReadRevision(readPhase) != version)
                    return new PackMetadataCapture(VnResult.VN_PACK_STALE_REVISION);
                if (bytes == null && json == null) return new PackMetadataCapture(VnResult.VN_CONTENT_NOT_LOADED);
                if (bytes == null || json == null) return new PackMetadataCapture(VnResult.VN_BAD_PACK);
                VnResult parsed = PackMetadata.Parse(json, bytes, name, scope, project, out PackMetadata names);
                if (parsed != VnResult.VN_OK) return new PackMetadataCapture(parsed);
                var inspectRange = positional && name != null ? range : null;
                parsed = PackMetadataNative.Inspect(inspectRange != null ? null : bytes, init, names, out VnPackInspectReportV1 facts,
                    out _, out _, false, fileLength: inspectRange != null ? entry.Length : 0, apk: inspectRange);
                if (parsed != VnResult.VN_OK) return new PackMetadataCapture(parsed);
                names.ProjectId = facts.projectId;
                return new PackMetadataCapture(VnResult.VN_OK, new PackMetadataInput
                {
                    Bytes = positional && name != null ? null : bytes, Json = json, Names = names, Facts = facts, SourceRevision = version,
                    FileLength = positional ? entry.Length : 0, ApkEntry = positional ? entry : null
                });
            }
            catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { throw; }
            catch (PackStorage.InvalidMember) { return new PackMetadataCapture(VnResult.VN_BAD_PACK); }
            catch (OutOfMemoryException) { return new PackMetadataCapture(VnResult.VN_DEVICE_ERROR); }
            catch { return new PackMetadataCapture(VnResult.VN_PACK_PROVIDER_FAILED); }
        }
    }

    internal readonly struct PackMetadataCapture
    {
        internal readonly VnResult Result;
        internal readonly PackMetadataInput Input;
        internal PackMetadataCapture(VnResult result, PackMetadataInput input = null) { Result = result; Input = input; }
    }
}
