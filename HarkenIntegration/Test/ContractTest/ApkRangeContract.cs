using System;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;

namespace Harken.Test
{
    internal static class ApkRangeContract
    {
        internal static unsafe bool Run()
        {
            string path = Path.Combine(Path.GetTempPath(), Guid.NewGuid() + ".apk");
            try
            {
                using (var archive = ZipFile.Open(path, ZipArchiveMode.Create))
                {
                    foreach (var name in new[] { "en/track.smf", "track.smf" })
                    {
                        using var stream = archive.CreateEntry("assets/packs/Media/" + name, CompressionLevel.NoCompression).Open();
                        stream.Write(new byte[] { 1, 2, 3, 4 });
                    }
                }
                var apk = ApkPackSource.FromUri("jar:" + new Uri(path).AbsoluteUri + "!/assets/packs");
                if (apk.Find("Media/fr/track.smf") != null) return false;
                using var range = apk.Find("Media/en/track.smf").Open();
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
                return passed;
            }
            finally { File.Delete(path); }
        }
    }
}
