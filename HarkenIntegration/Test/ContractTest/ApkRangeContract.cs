using System;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace Harken.Test
{
    internal static class ApkRangeContract
    {
        internal static unsafe bool Run()
        {
            string path = Path.Combine(Path.GetTempPath(), Guid.NewGuid() + ".apk");
            try
            {
                var id = new VnObjectId(0, 1);
                using (var archive = ZipFile.Open(path, ZipArchiveMode.Create))
                {
                    foreach (string name in new[] { "en/" + id + ".audio", "en/" + id + ".meta", id.ToString(), id + ".meta",
                        "de/" + id + ".first", "de/" + id + ".second", "fr/" + id + ".meta",
                        "ja/" + id + ".meta", "it/" + id + ".audio", "it/" + id + ".meta" })
                    {
                        using var stream = archive.CreateEntry("assets/packs/Media/" + name, CompressionLevel.NoCompression).Open();
                        bool runtimeMeta = name == "ja/" + id + ".meta" || name == "it/" + id + ".meta";
                        if (name.EndsWith(".meta", StringComparison.Ordinal))
                            stream.Write(Encoding.ASCII.GetBytes(runtimeMeta ? "HARKMED1" : "fileFormatVersion: 2\n"));
                        else stream.Write(new byte[] { 1, 2, 3, 4 });
                    }
                }
                var apk = ApkPackSource.FromUri("jar:" + new Uri(path).AbsoluteUri + "!/assets/packs");
                if (apk.FindMedia(id, "fr", out _) != VnResult.VN_CONTENT_NOT_LOADED ||
                    apk.FindMedia(id, "de", out _) != VnResult.VN_BAD_PACK ||
                    apk.FindMedia(id, "it", out _) != VnResult.VN_BAD_PACK ||
                    apk.FindMedia(id, "", out _) != VnResult.VN_OK ||
                    apk.FindMedia(id, "ja", out _) != VnResult.VN_OK ||
                    apk.FindMedia(id, "en", out var localized) != VnResult.VN_OK) return false;
                using var range = localized.Open();
                var desc = range.Descriptor;
                var read = Marshal.GetDelegateForFunctionPointer<VnByteSourceReadAtFn>(desc.readAt);
                VnReadIsCancelledFn cancel = state => state == IntPtr.Zero ? 0u : 1u;
                var view = new VnReadCancellationViewV1 { structSize = (uint)sizeof(VnReadCancellationViewV1),
                    isCancelled = Marshal.GetFunctionPointerForDelegate(cancel) };
                byte* data = stackalloc byte[4];
                data[1] = 255;
                uint count;
                bool passed = read(desc.userData, 3, (IntPtr)data, 4, (IntPtr)(&count), (IntPtr)(&view)) == 0 &&
                    count == 1 && data[0] == 4 && data[1] == 255 &&
                    read(desc.userData, 0, (IntPtr)data, 2, (IntPtr)(&count), (IntPtr)(&view)) == 0 &&
                    count == 2 && data[0] == 1 && data[1] == 2;
                view.context = new IntPtr(1);
                passed &= read(desc.userData, 1, (IntPtr)data, 2, (IntPtr)(&count), (IntPtr)(&view)) ==
                    VnConstants.VN_BYTE_READ_CANCELLED && count == 0;
                GC.KeepAlive(cancel);
                return passed && ConcurrentReads(path) && RefusesZip64(path);
            }
            finally { File.Delete(path); }
        }

        private static bool RefusesZip64(string path)
        {
            byte[] classic = File.ReadAllBytes(path);
            byte[] locator = new byte[20];
            new byte[] { 0x50, 0x4b, 0x06, 0x07 }.CopyTo(locator, 0);
            string zip64Path = path + ".zip64";
            try
            {
                using (var output = File.Create(zip64Path))
                {
                    output.Write(classic, 0, classic.Length - 22);
                    output.Write(locator);
                    output.Write(classic, classic.Length - 22, 22);
                }
                ApkPackSource.FromUri("jar:" + new Uri(zip64Path).AbsoluteUri + "!/assets/packs");
                return false;
            }
            catch (InvalidDataException error) { return error.Message.Contains("ZIP64"); }
            finally { File.Delete(zip64Path); }
        }

        private sealed class PausedReader : FileStream
        {
            internal readonly ManualResetEventSlim Reading = new ManualResetEventSlim();
            internal readonly ManualResetEventSlim Continue = new ManualResetEventSlim();

            internal PausedReader(string path) : base(path, FileMode.Open, FileAccess.Read, FileShare.Read) { }

            public override int Read(Span<byte> buffer)
            {
                Reading.Set();
                Continue.Wait();
                return base.Read(buffer);
            }

            protected override void Dispose(bool disposing)
            {
                if (disposing) { Reading.Dispose(); Continue.Dispose(); }
                base.Dispose(disposing);
            }
        }

        private static unsafe bool ConcurrentReads(string path)
        {
            var file = new PausedReader(path);
            using var range = new ApkRange(file, 0, 4);
            var desc = range.Descriptor;
            var read = Marshal.GetDelegateForFunctionPointer<VnByteSourceReadAtFn>(desc.readAt);
            VnReadIsCancelledFn cancel = context => context == IntPtr.Zero ? 0u : 1u;
            bool ReadByte(ulong offset, byte expected, bool cancelled)
            {
                var view = new VnReadCancellationViewV1 { structSize = (uint)sizeof(VnReadCancellationViewV1),
                    context = cancelled ? new IntPtr(1) : IntPtr.Zero, isCancelled = Marshal.GetFunctionPointerForDelegate(cancel) };
                byte value = 0;
                uint count;
                int result = read(desc.userData, offset, (IntPtr)(&value), 1, (IntPtr)(&count), (IntPtr)(&view));
                return cancelled ? result == VnConstants.VN_BYTE_READ_CANCELLED && count == 0 :
                    result == VnConstants.VN_BYTE_READ_OK && count == 1 && value == expected;
            }

            var first = Task.Run(() => ReadByte(0, (byte)'P', false));
            Task<bool> other = null;
            try
            {
                if (!file.Reading.Wait(TimeSpan.FromSeconds(5))) return false;
                other = Task.Run(() => ReadByte(1, 0, true) && ReadByte(1, (byte)'K', false));
                return other.Wait(TimeSpan.FromSeconds(5)) && other.Result;
            }
            finally
            {
                file.Continue.Set();
                if (!first.Result) throw new InvalidDataException("Overlapping APK reads changed the first offset.");
                other?.Wait();
                GC.KeepAlive(cancel);
            }
        }
    }
}
