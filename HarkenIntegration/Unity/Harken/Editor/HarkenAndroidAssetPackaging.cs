#if UNITY_ANDROID
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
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
            var seekable = new SortedSet<string>(StringComparer.Ordinal);
            CollectSeekableAssets(assets, seekable);
            CollectSeekableAssets(Application.streamingAssetsPath, seekable);
            KeepMediaSeekable(path, seekable, "LibraryExtension", required: true);
            KeepMediaSeekable(Path.Combine(path, "..", "launcher"), seekable, "ApplicationExtension", required: false);
        }

        private static void CollectSeekableAssets(string directory, SortedSet<string> seekable)
        {
            if (!Directory.Exists(directory)) return;
            void AddAsset(string path)
            {
                string relative = HarkenEditorCompatibility.RelativePath(directory, path).Replace('\\', '/');
                if (PackPaths.IsSafeRelativePath(relative)) seekable.Add("assets/" + relative);
            }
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
                AddAsset(init);
                var platform = new DirectoryInfo(Path.GetDirectoryName(init));
                foreach (var folder in platform.EnumerateDirectories().Prepend(platform))
                {
                    if ((folder != platform && folder.Name == "Media") || !PackPaths.IsMediaDirectory(folder)) continue;
                    foreach (var pack in folder.EnumerateFiles("*.bytes"))
                        if (File.Exists(Path.ChangeExtension(pack.FullName, ".json"))) AddAsset(pack.FullName);
                }
                var media = new DirectoryInfo(Path.Combine(platform.FullName, "Media"));
                if (!PackPaths.IsMediaDirectory(media)) continue;
                foreach (var source in media.EnumerateDirectories().Prepend(media))
                    foreach (var file in PackPaths.MediaFiles(source))
                    {
                        if (file.Extension.Equals(".meta", StringComparison.OrdinalIgnoreCase))
                        {
                            using var input = new BinaryReader(file.OpenRead());
                            if (!PackPaths.HasRuntimeMediaSignature(input.ReadBytes(8))) continue;
                        }
                        AddAsset(file.FullName);
                    }
            }
        }

        private static void KeepMediaSeekable(string module, SortedSet<string> seekable, string extension, bool required)
        {
            string project = Path.Combine(module, "build.gradle");
            bool kotlin = !File.Exists(project);
            if (kotlin) project += ".kts";
            if (!File.Exists(project))
            {
                if (required && seekable.Count > 0) throw new FileNotFoundException("Android Gradle module script was not generated.", project);
                return;
            }

            const string marker = " // Harken random-access assets";
            const string fileName = ".harken-uncompressed-assets.txt";
            string manifest = Path.Combine(module, fileName);
            string original = File.ReadAllText(project);
            string updated = Regex.Replace(original, @"(?m)^.*" + Regex.Escape(marker) + @"\r?\n?", "");
            if (seekable.Count > 0)
            {
                string paths = string.Join("\n", seekable) + "\n";
                if (!File.Exists(manifest) || File.ReadAllText(manifest) != paths)
                    File.WriteAllText(manifest, paths);
                string charset = kotlin ? "Charsets.UTF_8" : "\"UTF-8\"";
                string items = "file(\"" + fileName + "\").readLines(" + charset + ")";
                string setting = kotlin
                    ? "(extensions.getByName(\"android\") as com.android.build.api.dsl." + extension +
                        ").androidResources.noCompress.addAll(" + items + ")"
                    : "android.androidResources.noCompress.addAll(" + items + ")";
                if (!updated.EndsWith("\n", StringComparison.Ordinal)) updated += Environment.NewLine;
                updated += setting + marker + Environment.NewLine;
            }
            else File.Delete(manifest);
            if (updated != original) File.WriteAllText(project, updated);
        }
    }
}
#endif
