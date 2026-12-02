using System.Text;

namespace Harken
{
    public enum MediaLoadMode : uint
    {
        Resident = VnConstants.VN_MEDIA_LOAD_RESIDENT,
        Stream = VnConstants.VN_MEDIA_LOAD_STREAM
    }

    /// <summary>Registers standalone media on the control thread under its playable sound id.</summary>
    public static class MediaFiles
    {
        /// <summary>Sets the absolute Media directory for subsequent Pack activations.</summary>
        public static unsafe VnResult SetRoot(string directory)
        {
            if (string.IsNullOrEmpty(directory) || directory.IndexOf('\0') >= 0)
                return VnResult.VN_INVALID_ARG;
            if (!HarkenEngine.TryGetAbi(out var abi) || abi.minor < 9)
                return VnResult.VN_CAPABILITY_UNAVAILABLE;
            try
            {
                byte[] utf8 = Encoding.UTF8.GetBytes(directory + "\0");
                fixed (byte* pointer = utf8)
                    return HarkenNative.Vn_SetMediaRoot(pointer);
            }
            catch (System.OutOfMemoryException) { return VnResult.VN_DEVICE_ERROR; }
        }

        private static bool IsSupported()
            => HarkenEngine.TryGetAbi(out var abi) && abi.minor >= 7;

        public static unsafe VnResult Register(VnObjectId soundId, string path, MediaLoadMode loadMode)
        {
            if (string.IsNullOrEmpty(path) || path.IndexOf('\0') >= 0)
                return VnResult.VN_INVALID_ARG;
            if (!IsSupported()) return VnResult.VN_CAPABILITY_UNAVAILABLE;
            byte[] utf8 = Encoding.UTF8.GetBytes(path + "\0");
            fixed (byte* pointer = utf8)
                return HarkenNative.Vn_RegisterMediaFile(soundId, pointer, (uint)loadMode);
        }

        public static VnResult Unregister(VnObjectId soundId, MediaLoadMode loadMode)
            => IsSupported() ? HarkenNative.Vn_UnregisterMediaFile(soundId, (uint)loadMode)
                             : VnResult.VN_CAPABILITY_UNAVAILABLE;
    }
}
