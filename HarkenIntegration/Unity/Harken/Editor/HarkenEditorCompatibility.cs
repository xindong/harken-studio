using System.IO;
using UnityEditor;
#if UNITY_2020_3
using System;
using System.Linq;
#else
using UnityEditor.Build;
#endif

namespace Harken.Unity.Editor
{
    /// <summary>Editor and class-library calls that Unity 2020.3 does not provide.</summary>
    internal static class HarkenEditorCompatibility
    {
#if UNITY_2020_3
        // This version cannot save one asset, so other unsaved assets are written too.
        internal static void SaveAsset(UnityEngine.Object asset)
        {
            if (EditorUtility.IsDirty(asset)) AssetDatabase.SaveAssets();
        }

        internal static string[] GetScriptingDefines(BuildTargetGroup target)
        {
            PlayerSettings.GetScriptingDefineSymbolsForGroup(target, out string[] defines);
            return defines;
        }

        internal static void SetScriptingDefines(BuildTargetGroup target, string[] defines) =>
            PlayerSettings.SetScriptingDefineSymbolsForGroup(target, defines);

        internal static string RelativePath(string relativeTo, string path)
        {
            StringComparison comparison = Path.DirectorySeparatorChar == '\\'
                ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
            char[] separators = { Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar };
            string fullRoot = Path.GetFullPath(relativeTo), fullPath = Path.GetFullPath(path);
            if (!string.Equals(Path.GetPathRoot(fullRoot), Path.GetPathRoot(fullPath), comparison)) return path;
            string[] from = fullRoot.Split(separators, StringSplitOptions.RemoveEmptyEntries);
            string[] to = fullPath.Split(separators, StringSplitOptions.RemoveEmptyEntries);
            int common = 0;
            while (common < from.Length && common < to.Length && string.Equals(from[common], to[common], comparison))
                ++common;
            string[] parts = Enumerable.Repeat("..", from.Length - common).Concat(to.Skip(common)).ToArray();
            return parts.Length == 0 ? "." : string.Join(Path.DirectorySeparatorChar.ToString(), parts);
        }
#else
        internal static void SaveAsset(UnityEngine.Object asset) => AssetDatabase.SaveAssetIfDirty(asset);

        internal static string[] GetScriptingDefines(NamedBuildTarget target)
        {
            PlayerSettings.GetScriptingDefineSymbols(target, out string[] defines);
            return defines;
        }

        internal static void SetScriptingDefines(NamedBuildTarget target, string[] defines) =>
            PlayerSettings.SetScriptingDefineSymbols(target, defines);

        internal static string RelativePath(string relativeTo, string path) => Path.GetRelativePath(relativeTo, path);
#endif
    }
}
