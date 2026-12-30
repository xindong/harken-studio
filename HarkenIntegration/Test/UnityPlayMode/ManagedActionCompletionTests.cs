#if HARKEN_NATIVE_DEVELOPMENT || (!HARKEN_NATIVE_RELEASE && (UNITY_EDITOR || DEVELOPMENT_BUILD))
using System;
using System.Collections;
using System.IO;
using System.Runtime.InteropServices;
using Harken;
using Harken.Unity;
using NUnit.Framework;
using UnityEngine;
using UnityEngine.TestTools;

public sealed class ManagedActionCompletionTests
{
#if (UNITY_IOS || UNITY_VISIONOS || UNITY_TVOS) && !UNITY_EDITOR
    [DllImport("__Internal", CallingConvention = CallingConvention.Cdecl)]
#else
    [DllImport("HarkenEngineDev", CallingConvention = CallingConvention.Cdecl)]
#endif
    private static extern void VnPreview_PumpNullMixer(uint blocks);

    private string PackRoot => Path.Combine(Application.streamingAssetsPath, "D1");
    private HarkenAudioSystem runtime;
    private int completions;
    private ManagedActionResult latest;
    private bool visibleInCallback;

    [UnitySetUp]
    public IEnumerator SetUp()
    {
        Assert.IsTrue(File.Exists(Path.Combine(PackRoot, "Init.bytes")),
            "Run HarkenIntegration/Test/UnityPlayMode/prepare_fixture.py for this project before testing.");
        var host = new GameObject("ManagedActionCompletionTests");
        host.SetActive(false);
        runtime = host.AddComponent<HarkenAudioSystem>();
        Assert.AreEqual(VnResult.VN_OK,
            runtime.ConfigureBeforeStartup("D1", "Init.bytes", Array.Empty<ulong>(), true, false));
        Assert.AreEqual(VnResult.VN_OK,
            runtime.ConfigurePackSourceBeforeStartup(PackSource.FromDirectory(PackRoot)));
        host.SetActive(true);
        for (int i = 0; i < 400 && runtime.State == HarkenRuntimeState.Starting; ++i)
            yield return null;
        Assert.IsTrue(runtime.IsReady, runtime.LastStartupError);
        completions = 0;
        visibleInCallback = true;
        runtime.ActionCompleted += (system, result) =>
        {
            ++completions;
            latest = result;
            visibleInCallback &= system.TryGetActionResult(result.SessionId, new ActionFiring(result.FiringHandle),
                out var stored) && stored.Info.acceptedLogicSequence == result.Info.acceptedLogicSequence;
        };
    }

    [UnityTearDown]
    public IEnumerator TearDown()
    {
        if (!runtime) yield break;
        runtime.ShutdownRuntime();
        UnityEngine.Object.Destroy(runtime.gameObject);
        yield return null;
    }

    [Test]
    public void UnknownVariableReportsEveryResultWithoutConsoleErrors()
    {
        var variable = runtime.gameObject.AddComponent<HarkenVariable>();
        JsonUtility.FromJsonOverwrite("{\"variableName\":\"Monster\",\"projectId\":\"" +
            runtime.Session.ProjectId + "\",\"setOnEnable\":false}", variable);
        int observed = 0;
        runtime.OperationCompleted += (_, operation, result) =>
        {
            if (operation == "HarkenVariable.SetValue(Monster)" && result == VnResult.VN_UNKNOWN_ID)
                ++observed;
        };
        for (int i = 0; i < 8; ++i)
            Assert.AreEqual(VnResult.VN_UNKNOWN_ID, variable.SetValue(i));
        Assert.AreEqual(8, observed);
        Assert.AreEqual(VnResult.VN_UNKNOWN_ID, variable.LastResult);
        Assert.AreEqual(VnResult.VN_UNKNOWN_ID, runtime.LastResult);
        Assert.AreEqual("HarkenVariable.SetValue(Monster)", runtime.LastOperation);
        LogAssert.NoUnexpectedReceived();
    }

    [Test]
    public void ActionPreparationErrorIdentifiesTheRequestedAction()
    {
        const string name = "MissingAction";
        LogAssert.Expect(LogType.Error, "Harken operation failed: " + Actions.Describe(VnResult.VN_CONTENT_NOT_LOADED, name));
        Assert.AreEqual(VnResult.VN_CONTENT_NOT_LOADED,
            runtime.PlayAction(name, runtime.Session.ProjectId, out var firing));
        Assert.IsFalse(firing.IsValid);
        Assert.AreEqual("HarkenAudioSystem.PlayAction", runtime.LastOperation);
        Assert.AreEqual(VnResult.VN_CONTENT_NOT_LOADED, runtime.LastResult);
    }

    private ActionFiring Play(string name)
    {
        Assert.AreEqual(VnResult.VN_OK, runtime.PlayAction(name, runtime.Session.ProjectId, out var firing), name);
        return firing;
    }

    // Withhold Update long enough to miss the fixture's 500 ms deadlines. Never poll the firing before collection.
    private static void DriveToCompletion()
    {
        VnPreview_PumpNullMixer(460);
        for (int i = 0; i < 8; ++i)
        {
            Assert.AreEqual(VnResult.VN_OK, HarkenEngine.Update());
            VnPreview_PumpNullMixer(4);
        }
    }

    [UnityTest]
    public IEnumerator BothCollectionPathsPreserveAllTerminalOutcomes()
    {
        ulong session = runtime.PlaybackSessionId;
        Assert.AreNotEqual(0ul, session);
        var cases = new[]
        {
            ("PlayShort", VnActionFiringOutcome.VN_ACTION_OUTCOME_SUCCEEDED,
                VnActionTerminalReason.VN_ACTION_TERMINAL_NATURAL, -1),
            ("PlayDelayed", VnActionFiringOutcome.VN_ACTION_OUTCOME_FAILED,
                VnActionTerminalReason.VN_ACTION_TERMINAL_DEADLINE, 0),
            ("PlayPartial", VnActionFiringOutcome.VN_ACTION_OUTCOME_SUCCEEDED_WITH_STEP_FAILURE,
                VnActionTerminalReason.VN_ACTION_TERMINAL_DEADLINE, 1),
            ("PlayLong", VnActionFiringOutcome.VN_ACTION_OUTCOME_CANCELLED,
                VnActionTerminalReason.VN_ACTION_TERMINAL_STOP_REQUESTED, -1)
        };
        foreach (bool viaPlay in new[] { false, true })
        foreach (var (name, outcome, reason, failedIndex) in cases)
        {
            int before = completions;
            var firing = Play(name);
            Assert.IsFalse(runtime.TryGetActionResult(session, firing, out _));
            if (name == "PlayLong") Assert.AreEqual(VnResult.VN_OK, firing.Stop(0));
            DriveToCompletion();
            if (viaPlay) Play("PlayShort");
            else yield return null;

            Assert.AreEqual(VnResult.VN_STALE_HANDLE, firing.Query(out _), name);
            Assert.IsTrue(runtime.TryGetActionResult(session, firing, out var result), name);
            Assert.AreEqual(before + 1, completions, name);
            Assert.IsTrue(visibleInCallback);
            Assert.AreEqual(session, latest.SessionId);
            Assert.AreEqual(firing.Handle, latest.FiringHandle);
            Assert.AreEqual(latest.Info.acceptedLogicSequence, result.Info.acceptedLogicSequence);
            Assert.AreNotEqual(0ul, result.Info.actionId.high | result.Info.actionId.low);
            Assert.AreEqual((uint)outcome, result.Info.outcome, name);
            Assert.AreEqual((uint)reason, result.Info.terminalReason, name);
            Assert.AreEqual(VnResult.VN_OK, result.StepQueryResult);
            Assert.AreEqual(failedIndex >= 0, result.FirstFailedStep.HasValue);
            if (failedIndex >= 0)
            {
                var step = result.FirstFailedStep.Value;
                Assert.AreEqual((uint)failedIndex, step.authoredEventIndex);
                Assert.AreEqual((int)VnResult.VN_BACKPRESSURE, step.result);
            }
            if (viaPlay) DriveToCompletion();
            yield return null;
            Assert.AreEqual(before + (viaPlay ? 2 : 1), completions);
        }
    }

    [UnityTest]
    public IEnumerator StopDoesNotHideAnEarlierFailure()
    {
        var firing = Play("PlayFailedThenStop");
        DriveToCompletion();
        Assert.AreEqual(VnResult.VN_OK, firing.Stop(0));
        DriveToCompletion();
        yield return null;
        Assert.AreEqual(1, completions);
        Assert.AreEqual((uint)VnActionFiringOutcome.VN_ACTION_OUTCOME_CANCELLED, latest.Info.outcome);
        Assert.IsTrue(latest.FirstFailedStep.HasValue);
        Assert.AreEqual(0u, latest.FirstFailedStep.Value.authoredEventIndex);
        Assert.AreEqual((int)VnResult.VN_BACKPRESSURE, latest.FirstFailedStep.Value.result);
    }

    [UnityTest]
    public IEnumerator ReentrantPlayAndRestartKeepSessionsSeparate()
    {
        ulong original = runtime.PlaybackSessionId;
        ActionFiring nested = default;
        ulong stopped = original;
        VnResult play = default, shutdown = default, startup = default;
        runtime.ActionCompleted += (system, result) =>
        {
            if (completions == 1) play = system.PlayAction("PlayShort", system.Session.ProjectId, out nested);
            if (completions != 2) return;
            shutdown = system.ShutdownRuntime();
            stopped = system.PlaybackSessionId;
            startup = system.StartRuntime(PackRoot);
        };
        var first = Play("PlayShort");
        DriveToCompletion();
        yield return null;
        Assert.AreEqual(1, completions);
        Assert.AreEqual(VnResult.VN_OK, play);
        Assert.IsTrue(nested.IsValid);
        DriveToCompletion();
        yield return null;
        Assert.AreEqual(2, completions);
        Assert.AreEqual(VnResult.VN_OK, shutdown);
        Assert.AreEqual(0ul, stopped);
        Assert.AreEqual(VnResult.VN_OK, startup, runtime.LastStartupError);
        ulong current = runtime.PlaybackSessionId;
        Assert.AreNotEqual(0ul, current);
        Assert.AreNotEqual(original, current);
        Assert.IsTrue(runtime.TryGetActionResult(original, first, out _));
        Assert.IsTrue(runtime.TryGetActionResult(original, nested, out _));
        Assert.IsFalse(runtime.TryGetActionResult(current, first, out _));
        var next = Play("PlayShort");
        DriveToCompletion();
        yield return null;
        Assert.IsTrue(runtime.TryGetActionResult(current, next, out _));
        Assert.AreEqual(3, completions);
        Assert.IsTrue(visibleInCallback);
    }

    [UnityTest]
    public IEnumerator OverflowEvictsOnlyTheOldestResults()
    {
        ulong session = runtime.PlaybackSessionId;
        var firings = new ActionFiring[HarkenAudioSystem.ActionResultCapacity + 1];
        for (int i = 0; i < firings.Length; ++i)
        {
            firings[i] = Play("PlayShort");
            DriveToCompletion();
        }
        yield return null;
        Assert.AreEqual(firings.Length, completions);
        Assert.AreEqual(1ul, runtime.EvictedActionResultCount);
        Assert.IsTrue(visibleInCallback);
        for (int i = 0; i < firings.Length; ++i)
            Assert.AreEqual(i != 0, runtime.TryGetActionResult(session, firings[i], out _));

        // Measure warmed hits and misses only. Posting itself also prepares Packs.
        int found = 0;
        long before = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < 1000; ++i)
        {
            if (runtime.TryGetActionResult(session, firings[0], out _)) ++found;
            if (runtime.TryGetActionResult(session, firings[1], out _)) ++found;
        }
        long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
        Assert.AreEqual(1000, found);
        Assert.AreEqual(0L, allocated);
    }
}
#endif
