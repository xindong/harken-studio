using System;
using Harken;

namespace Harken.Test
{
    internal static class ActionLanguageContract
    {
        // The Engine-only gate has no Studio installation. Verify its public admission contract:
        // selecting a directory member with a stale content handle must never post another copy.
        public static unsafe void CheckNativeAdmission()
        {
            const string name = "PlayVoice";
            byte* key = stackalloc byte[129];
            for (int i = 0; i < name.Length; ++i) key[i] = (byte)name[i];
            key[name.Length] = 0;
            VnResidentDirectoryMemberV1 row = default;
            fixed (char* chars = name)
            {
                var desc = new VnNamedResidentPostV1
                {
                    structSize = (uint)sizeof(VnNamedResidentPostV1), keys = (IntPtr)key, keyCapacity = 129,
                    name = (IntPtr)chars, nameUnits = (uint)name.Length, rows = (IntPtr)(&row), rowCount = 1,
                    initHandle = 1, setRevision = 1
                };
                var result = HarkenNative.Vn_PostNamedResidentActionV1(desc, out ulong firing);
                if (result != VnResult.VN_STALE_HANDLE || firing != 0)
                    throw new InvalidOperationException("selected stale language content returned " + result + ", firing " + firing);
            }
            Console.WriteLine("[Action language] Native selected-content admission PASS.");
        }
    }
}
