using Harken.Unity;
using NUnit.Framework;
using UnityEngine;

public sealed class LegacyVoiceSettingsTests
{
    [Test]
    public void LoadingAnOldProjectKeepsThePlatformWithoutRestoringAVoiceCap()
    {
        var settings = ScriptableObject.CreateInstance<HarkenProjectSettings>();
        try
        {
            JsonUtility.FromJsonOverwrite("{\"packPlatform\":\"PC_Low\",\"maxVoices\":8}", settings);

            Assert.AreEqual("PC_Low", settings.PlatformName);
#pragma warning disable CS0618 // Verify the getter used by clients compiled against older packages.
            Assert.AreEqual(0u, settings.MaxVoices);
#pragma warning restore CS0618
        }
        finally
        {
            Object.DestroyImmediate(settings);
        }
    }
}
