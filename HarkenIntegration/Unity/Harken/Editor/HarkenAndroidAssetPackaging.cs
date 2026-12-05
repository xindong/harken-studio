#if UNITY_ANDROID
using System;
using System.IO;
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

        private static bool ContainsPack(string directory) => Directory.Exists(directory) &&
            Directory.GetFiles(directory, "Init.bytes", SearchOption.AllDirectories).Length != 0;

        private static void KeepMediaSeekable(string project)
        {
            const string setting = "android.aaptOptions.noCompress 'bytes', 'smf'";
            if (File.ReadAllText(project).IndexOf(setting, StringComparison.Ordinal) < 0)
                File.AppendAllText(project, Environment.NewLine + setting + Environment.NewLine);
        }
    }
}
#endif
