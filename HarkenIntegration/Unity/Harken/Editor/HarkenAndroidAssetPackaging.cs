#if UNITY_ANDROID
using System;
using System.IO;
using System.Text;
using UnityEditor.Android;
using UnityEngine;

namespace Harken.Unity.Editor
{
    internal sealed class HarkenAndroidAssetPackaging : IPostGenerateGradleAndroidProject
    {
        public int callbackOrder => 0;

        public void OnPostGenerateGradleAndroidProject(string path)
        {
            string assets = Path.Combine(path, "src", "main", "assets");
            if (!ContainsPack(assets) && !ContainsPack(Application.streamingAssetsPath))
                return;

            KeepMediaSeekable(Path.Combine(path, "build.gradle"));
            string launcher = Path.Combine(path, "..", "launcher", "build.gradle");
            if (File.Exists(launcher)) KeepMediaSeekable(launcher);
        }

        private static bool ContainsPack(string directory)
        {
            if (!Directory.Exists(directory)) return false;
            foreach (string init in Directory.EnumerateFiles(directory, "Init.bytes", SearchOption.AllDirectories))
            {
                try
                {
                    using var binary = File.OpenRead(init);
                    byte[] prefix = PackStorage.ReadBinary(binary, out bool compressed, metadataOnly: true);
                    if (!PackMetadata.HasPackHeader(prefix)) continue;
                    using var inflated = compressed ? new MemoryStream(prefix, false) : null;
                    Stream image = (Stream)inflated ?? binary;
                    // HkPackFileHeader stores headerBytes, fileBytes and packKind after the magic and version.
                    const uint headerBytes = 44, initKind = 2;
                    if (image.Length < headerBytes) continue;
                    image.Position = 8;
                    using var reader = new BinaryReader(image, Encoding.UTF8, true);
                    if (reader.ReadUInt32() == headerBytes && reader.ReadUInt64() == (ulong)image.Length &&
                        reader.ReadUInt32() == initKind)
                        return true;
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            return false;
        }

        private static void KeepMediaSeekable(string project)
        {
            const string setting = "android.aaptOptions.noCompress 'bytes', 'smf'";
            if (File.ReadAllText(project).IndexOf(setting, StringComparison.Ordinal) < 0)
                File.AppendAllText(project, Environment.NewLine + setting + Environment.NewLine);
        }
    }
}
#endif
