#if UNITY_2020_3
using System.IO;
using UnityEditor.Build;
using UnityEditor.Build.Reporting;
using UnityEditor.UnityLinker;

namespace Harken.Unity.Editor
{
    /// <summary>
    /// Keeps the runtime assemblies whole under managed stripping. Unity only discovers link.xml under Assets,
    /// so a file shipped in Packages would be ignored.
    /// </summary>
    internal sealed class HarkenLinkerPreservation : IUnityLinkerProcessor
    {
        private const string LinkXml =
            "<linker>\n" +
            "  <assembly fullname=\"Harken.Core\" preserve=\"all\"/>\n" +
            "  <assembly fullname=\"Harken.Unity\" preserve=\"all\"/>\n" +
            "</linker>\n";

        public int callbackOrder => 0;

        public string GenerateAdditionalLinkXmlFile(BuildReport report, UnityLinkerBuildPipelineData data)
        {
            string path = Path.GetFullPath(Path.Combine("Temp", "HarkenLink.xml"));
            File.WriteAllText(path, LinkXml);
            return path;
        }

        public void OnBeforeRun(BuildReport report, UnityLinkerBuildPipelineData data) { }
        public void OnAfterRun(BuildReport report, UnityLinkerBuildPipelineData data) { }
    }
}
#endif
