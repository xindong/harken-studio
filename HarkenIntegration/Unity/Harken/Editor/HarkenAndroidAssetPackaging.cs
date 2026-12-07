#if UNITY_ANDROID
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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
            var suffixes = new SortedSet<string>(StringComparer.Ordinal);
            CollectSeekableSuffixes(assets, suffixes);
            CollectSeekableSuffixes(Application.streamingAssetsPath, suffixes);
            if (suffixes.Count == 0) return;
            string setting = "android.aaptOptions.noCompress " + string.Join(", ",
                suffixes.Select(suffix => "'" + suffix.Replace("\\", "\\\\").Replace("'", "\\'") + "'"));
            KeepMediaSeekable(Path.Combine(path, "build.gradle"), setting);
            string launcher = Path.Combine(path, "..", "launcher", "build.gradle");
            if (File.Exists(launcher)) KeepMediaSeekable(launcher, setting);
        }

        private static void CollectSeekableSuffixes(string directory, SortedSet<string> suffixes)
        {
            if (!Directory.Exists(directory)) return;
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
                    if (reader.ReadUInt32() != headerBytes || reader.ReadUInt64() != (ulong)image.Length ||
                        reader.ReadUInt32() != initKind) continue;
                }
                catch (IOException) { continue; }
                catch (UnauthorizedAccessException) { continue; }
                suffixes.Add("bytes");
                var media = new DirectoryInfo(Path.Combine(Path.GetDirectoryName(init), "Media"));
                if (!PackPaths.IsMediaDirectory(media)) continue;
                foreach (var source in media.EnumerateDirectories().Prepend(media))
                    foreach (var file in PackPaths.MediaFiles(source))
                    {
                        if (file.Extension.Equals(".meta", StringComparison.OrdinalIgnoreCase) &&
                            File.Exists(Path.ChangeExtension(file.FullName, null))) continue;
                        suffixes.Add(file.Extension.Length == 0 ? file.Name : file.Extension.Substring(1));
                    }
            }
        }

        private static void KeepMediaSeekable(string project, string setting)
        {
            if (File.ReadAllText(project).IndexOf(setting, StringComparison.Ordinal) < 0)
                File.AppendAllText(project, Environment.NewLine + setting + Environment.NewLine);
        }
    }
}
#endif
