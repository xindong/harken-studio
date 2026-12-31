#if HARKEN_NATIVE_DEVELOPMENT || (!HARKEN_NATIVE_RELEASE && (UNITY_EDITOR || DEVELOPMENT_BUILD))
#define HARKEN_ENGINE_DEV
#endif
using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using UnityEngine;
using UnityEngine.Events;
using Harken;

namespace Harken.Unity
{
    public enum HarkenRuntimeState
    {
        Stopped,
        Starting,
        Ready,
        Suspended,
        Failed,
        ShuttingDown
    }

    public interface IHarkenRuntimeParticipant
    {
        int ShutdownOrder { get; }
        void BeforeRuntimeShutdown();
    }

    [Serializable]
    public sealed class HarkenRuntimeResultEvent : UnityEvent<string>
    {
    }

    /// <summary>A terminal snapshot of one PlayAction request. The system owns the native handle.</summary>
    public readonly struct ManagedActionResult
    {
        public readonly ulong SessionId;
        public readonly ulong FiringHandle;
        public readonly VnActionFiringInfo Info;
        /// <summary>The first failed direct step in authored order, including failures before a stop.</summary>
        public readonly VnActionStepResult? FirstFailedStep;
        /// <summary>Failure to read step details, independent of the playback outcome and native release.</summary>
        public readonly VnResult StepQueryResult;

        internal ManagedActionResult(ulong sessionId, ActionFiring firing, in VnActionFiringInfo info)
        {
            SessionId = sessionId;
            FiringHandle = firing.Handle;
            Info = info;
            FirstFailedStep = null;
            StepQueryResult = VnResult.VN_OK;
            // Cancellation takes precedence over prior failures in the native outcome.
            if (info.outcome == (uint)VnActionFiringOutcome.VN_ACTION_OUTCOME_SUCCEEDED) return;
            for (uint i = 0; i < info.directStepCount; ++i)
            {
                StepQueryResult = firing.QueryStep(i, out VnActionStepResult step);
                if (StepQueryResult != VnResult.VN_OK) break;
                if (step.state != (uint)VnActionStepState.VN_ACTION_STEP_FAILED) continue;
                FirstFailedStep = step;
                break;
            }
        }
    }

    [DefaultExecutionOrder(-10000)]
    public partial class HarkenAudioSystem : MonoBehaviour
    {
        private const int SuccessMessageCacheCapacity = 64;
        [SerializeField] private bool autoInitialize = true;
        [SerializeField, HideInInspector] private string packRoot = "Audio/GeneratedPacks";
        [SerializeField, HideInInspector] private string initPack = "Init.bytes";
        [SerializeField, HideInInspector] private string packPlatform = string.Empty;
        [SerializeField, HideInInspector] private string language = string.Empty;
        [SerializeField, HideInInspector] private ulong[] startupPackStableIds = Array.Empty<ulong>();
        private bool lifecycleConfigured;
        private bool languageConfigured;
        private bool platformConfigured;
        private bool initPackConfigured;
        [SerializeField, HideInInspector] private bool nullDevice;
        [SerializeField] private bool persistAcrossScenes = true;
        [SerializeField, HideInInspector] private bool suppressUnityAudio;
        [SerializeField] private bool shutdownWhenDisabled;
        [SerializeField, HideInInspector] private bool unityAudioCaptured;
        [SerializeField, HideInInspector] private bool previousUnityAudioPause;
        [SerializeField, HideInInspector] private float previousUnityAudioVolume;
        [SerializeField] private UnityEvent ready = new UnityEvent();
        [SerializeField] private HarkenRuntimeResultEvent failed =
            new HarkenRuntimeResultEvent();
        [SerializeField] private HarkenRuntimeResultEvent resultObserved =
            new HarkenRuntimeResultEvent();

        private PackBootstrapSession session;
        private HarkenCallbacks.Registration notificationRegistration;
        private HarkenCallbacks.Registration logRegistration;
        private readonly List<IHarkenRuntimeParticipant> participants =
            new List<IHarkenRuntimeParticipant>();
        private readonly List<HarkenPack> pendingPackLoads =
            new List<HarkenPack>();
        private bool shuttingDown;
        private bool disabling;
        private bool hostExiting;
        private bool hasPendingShutdown;
        private ShutdownCompletion pendingShutdown;
        private bool starting;
        private bool publishingStartupResult;
        private bool applicationPaused;
        private bool startupReadyPending;
        private PackBootstrapSession publishingReadySession;
        private Coroutine startupCoroutine;
        private readonly Dictionary<string, string> successMessages =
            new Dictionary<string, string>(SuccessMessageCacheCapacity, StringComparer.Ordinal);
        private readonly List<FiringCleanup> firingCleanup = new List<FiringCleanup>();
        private bool collectingFirings;
        private readonly List<PackCleanup> packCleanup = new List<PackCleanup>();
        private bool collectingPacks;
        private readonly List<EmitterCleanup> emitterCleanup = new List<EmitterCleanup>();
        private bool collectingEmitters;
        private ManagedFiringTable managedFirings;
        private bool collectingManagedFirings;
        private static long nextPlaybackSessionId;
        private readonly ManagedActionResult[] actionResults = new ManagedActionResult[ActionResultCapacity];
        private int nextActionResult;
#if HARKEN_SDK_TEST_NULL_PUMP
        private int managedVisitsLastPass;
#endif
        private ulong managedCallerSeed;
        private readonly HarkenSpatialSources spatialSources = new HarkenSpatialSources();
        private string runtimeFailureOperation;
        private VnResult runtimeFailureResult;
        private int gameThreadId;

        private struct ShutdownCompletion
        {
            public PackBootstrapSession Session;
            public HarkenRuntimeState State;
            public string Operation;
            public VnResult Result;
            public VnResult TermResult;
            public bool RuntimeFailed;
            public bool PublishFailure;
        }

        internal struct ManagedFiring
        {
            public ActionFiring Firing;
            public HarkenSpatialSource Source;
            public ActionPreparation Resources;
            public int Previous, Next;
            public bool Collectible;
            public bool CompletionRecorded;
            public bool Observed;
            public VnResult LastResult;
            public bool LastWasRelease;
            public bool ResourcesObserved;
            public VnResult LastResourcesResult;
        }
        internal sealed class ManagedFiringTable
        {
            internal readonly ulong SessionId = unchecked((ulong)Interlocked.Increment(ref nextPlaybackSessionId));
            private const int PageSize = 32;
            private readonly List<ManagedFiring[]> pages = new List<ManagedFiring[]>();
            private int free = -1;
            private int first = -1, last = -1;
            internal int First => first;
            internal int Last => last;
            internal int Count { get; private set; }
            internal ref ManagedFiring this[int index] => ref pages[index / PageSize][index % PageSize];

            internal int Reserve()
            {
                if (free < 0)
                {
                    if (pages.Count >= int.MaxValue / PageSize) throw new OutOfMemoryException();
                    int start = pages.Count * PageSize;
                    var page = new ManagedFiring[PageSize];
                    for (int i = 0; i < PageSize - 1; ++i) page[i].Next = start + i + 1;
                    page[PageSize - 1].Next = -1;
                    pages.Add(page);
                    free = start;
                }
                int index = free;
                ref ManagedFiring row = ref this[index];
                free = row.Next;
                row.Previous = last;
                row.Next = -1;
                if (last >= 0) this[last].Next = index;
                else first = index;
                last = index;
                ++Count;
                return index;
            }

            internal void Return(int index)
            {
                ref ManagedFiring row = ref this[index];
                if (row.Previous >= 0) this[row.Previous].Next = row.Next;
                else first = row.Next;
                if (row.Next >= 0) this[row.Next].Previous = row.Previous;
                else last = row.Previous;
                row = default;
                row.Next = free;
                free = index;
                --Count;
            }
        }

        private struct EmitterCleanup
        {
            public Emitter Emitter;
            public PackBootstrapSession Session;
            public uint FadeMs;
            public bool StopAccepted;
            public bool Observed;
            public VnResult LastResult;
        }

        private struct PackCleanup
        {
            public Pack Pack;
            public PackBootstrapSession Session;
            public ulong StableId;
            public VnResult LastResult;
        }

        private struct FiringCleanup
        {
            public ActionFiring Firing;
            public ActionPreparation Resources;
            public PackBootstrapSession Session;
            public uint FadeMs;
            public bool StopAccepted;
            public bool StopObserved;
            public VnResult LastStopResult;
            public bool ResourcesObserved;
            public VnResult LastResourcesResult;
        }

        public static HarkenAudioSystem Instance { get; private set; }
        public HarkenRuntimeState State { get; private set; }
        public bool IsReady => State == HarkenRuntimeState.Ready;
        public VnResult LastResult { get; private set; } = VnResult.VN_OK;
        public string LastOperation { get; private set; } = string.Empty;
        public string PackRootPath { get; private set; } = string.Empty;
        public string LastStartupError { get; private set; } = string.Empty;
        public VnResult LastRemoteResult { get; private set; } = VnResult.VN_OK;
        public string LastRemoteError { get; private set; } = string.Empty;
        public PackBootstrapSession Session => session;
        /// <summary>Capture with PlayAction. Zero means no active managed session.</summary>
        public ulong PlaybackSessionId => session != null && session.IsActive ? managedFirings?.SessionId ?? 0 : 0;
        /// <summary>Recent results kept per component, including across session restarts.</summary>
        public const int ActionResultCapacity = 64;
        /// <summary>Number of completed requests evicted from this component's history, oldest first.</summary>
        public ulong EvictedActionResultCount { get; private set; }
        public string Language => session != null ? session.Language : language;
        public int PendingPackLoadCount => pendingPackLoads.Count;
        public bool IsPreparationComplete
        {
            get
            {
                if (!IsReady || session == null || !session.IsStartupComplete ||
                    pendingPackLoads.Count != 0)
                    return false;
                foreach (IHarkenRuntimeParticipant participant in participants)
                {
                    if (participant is HarkenPack pack && pack &&
                        pack.isActiveAndEnabled && pack.LoadOnReady && !pack.IsLoaded)
                        return false;
                }
                return true;
            }
        }

        public event Action<HarkenAudioSystem> BecameReady;
        /// <summary>Raised once when the system observes a terminal result, including cancellation.</summary>
        public event Action<HarkenAudioSystem, ManagedActionResult> ActionCompleted;
        public event Action<HarkenAudioSystem, string, VnResult> OperationCompleted;
        public event HarkenCallbacks.NotificationHandler NotificationReceived;
        public event Action<HarkenAudioSystem, RuntimeFaultInfo> RuntimeRecreationRequired;
        public event Action<HarkenAudioSystem, HarkenRuntimeState, string, VnResult> RuntimeEnded;

        public VnResult ConfigureLifecycleBeforeStartup(bool suppressAudio, bool stopWhenDisabled)
        {
            if (session != null || starting || shuttingDown)
                return ObserveResult("HarkenAudioSystem.ConfigureLifecycleBeforeStartup", VnResult.VN_INVALID_ARG);
            suppressUnityAudio = suppressAudio;
            shutdownWhenDisabled = stopWhenDisabled;
            lifecycleConfigured = true;
            return ObserveResult("HarkenAudioSystem.ConfigureLifecycleBeforeStartup", VnResult.VN_OK);
        }

        public VnResult RetryRemoteCommunication()
        {
            if (!IsGameplayThread())
                return ObserveRemoteResult("Start", VnResult.VN_INVALID_ARG);
            if (Instance != this || session == null || !session.IsActive || shuttingDown || hostExiting)
                return ObserveRemoteResult("Start", VnResult.VN_NOT_INITIALIZED);
            return ObserveRemoteResult("Start", HarkenProjectSettings.StartCommunication(session.ProjectId));
        }

        public VnResult QueryRemoteCommunication(out VnRemoteStatus status)
            => RemoteCommunication.GetStatus(out status);

        private VnResult ObserveRemoteResult(string operation, VnResult result)
        {
            LastRemoteResult = result;
            LastRemoteError = result == VnResult.VN_OK
                ? string.Empty : "Harken remote " + operation + ": " + result;
            if (result != VnResult.VN_OK) Debug.LogWarning(LastRemoteError, this);
            return result;
        }

        public VnResult SetMasterVolume(float volume)
        {
            const string operation = "HarkenAudioSystem.SetMasterVolume";
            PackBootstrapSession owner = session;
            if (!IsReady || owner == null || !owner.IsActive || shuttingDown)
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            if (float.IsNaN(volume) || float.IsInfinity(volume))
                return ObserveResult(operation, VnResult.VN_INVALID_ARG);
            volume = Mathf.Clamp01(volume);
            float volumeDb = volume == 0f ? -960f : 20f * Mathf.Log10(volume);
            return ObserveResult(operation,
                HarkenEngine.SetBusOutputVolume(VnConstants.VN_BUS_MASTER, volumeDb, 0));
        }

        /// <summary>
        /// Prepares the Action resource closure synchronously and posts once. Managed ownership lasts
        /// until natural completion or session shutdown; preload with Session.PrepareActions to avoid cold I/O.
        /// The returned handle may be queried or stopped; callers must not release it.
        /// </summary>
        public VnResult PlayAction(string actionName, string projectId, out ActionFiring firing)
            => PlayAction(actionName, projectId, managedCallerSeed++, out firing);

        public VnResult PlayAction(string actionName, string projectId, ulong callerSeed, out ActionFiring firing)
            => PlayActionCore(actionName, projectId, callerSeed, null, out firing);

        public VnResult CreateSpatialSource(Transform target, out HarkenSpatialSource source)
        {
            source = null;
            if (publishingSpatial) return VnResult.VN_IN_USE;
            if (!IsReady || shuttingDown) return VnResult.VN_NOT_INITIALIZED;
            return spatialSources.Create(this, session, target, out source);
        }

        public VnResult PlayAction(string actionName, string projectId, HarkenSpatialSource source, out ActionFiring firing)
        {
            firing = default;
            if (source == null) return ObserveResult("HarkenAudioSystem.PlayAction", VnResult.VN_INVALID_ARG);
            return PlayActionCore(actionName, projectId, managedCallerSeed++, source, out firing);
        }

        private VnResult PlayActionCore(string actionName, string projectId, ulong callerSeed,
            HarkenSpatialSource source, out ActionFiring firing)
        {
            const string operation = "HarkenAudioSystem.PlayAction";
            firing = default;
            if (publishingSpatial) return VnResult.VN_IN_USE;
            PackBootstrapSession owner = session;
            if (!IsReady || owner == null || !owner.IsActive || shuttingDown)
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            if (!IsPreparationComplete) return ObserveResult(operation, VnResult.VN_CONTENT_NOT_LOADED);
            CollectManagedFirings();
            if (!IsReady || !owner.IsActive || !ReferenceEquals(owner, session))
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            if (!IsPreparationComplete) return ObserveResult(operation, VnResult.VN_CONTENT_NOT_LOADED);
            CaptureUnityAudio();
            ManagedFiringTable slots = managedFirings;
            int slot;
            try { slot = slots.Reserve(); }
            catch (OutOfMemoryException) { return ObserveResult(operation, VnResult.VN_OUT_OF_MEMORY); }
            if (source != null)
            {
                VnResult retained = source.Retain(this, owner);
                if (retained != VnResult.VN_OK)
                {
                    slots.Return(slot);
                    return ObserveResult(operation, retained);
                }
            }
            slots[slot].Source = source;
            VnResult result;
            try
            {
                result = owner.PrepareActions(new[] { actionName }, projectId, out slots[slot].Resources);
            }
            catch (OutOfMemoryException)
            {
                ReleaseManagedResources(slots, slot);
                return ObserveResult(operation, VnResult.VN_OUT_OF_MEMORY);
            }
            if (!owner.IsActive || !ReferenceEquals(owner, session))
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            if (!IsReady || shuttingDown || !IsPreparationComplete)
            {
                ReleaseManagedResources(slots, slot);
                return ObserveResult(operation, !IsReady || shuttingDown
                    ? VnResult.VN_NOT_INITIALIZED : VnResult.VN_CONTENT_NOT_LOADED);
            }
            // Loading Packs changes the native publication generation. Bind only after preparation.
            ActionResolved resolved = default;
            if (result == VnResult.VN_OK)
                result = Actions.Resolve(actionName, projectId, out resolved);
            Emitter emitter = Emitter.None;
            if (result == VnResult.VN_OK && source != null)
                result = source.Validate(this, owner, out emitter);
            SpatialPost publication = default;
            try
            {
                if (result == VnResult.VN_OK)
                    result = BeginSpatialPost(owner, null, source, out publication);
                if (result == VnResult.VN_OK)
                    result = Actions.Post(in resolved, emitter, callerSeed, out firing);
                if (result == VnResult.VN_OK) slots[slot].Firing = firing;
            }
            finally { EndSpatialPost(in publication); }
            if (!owner.IsActive || !ReferenceEquals(owner, session))
            {
                firing = default;
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            }
            if (result != VnResult.VN_OK) ReleaseManagedResources(slots, slot);
            else slots[slot].Collectible = true;
            NotifySpatialPost(in publication);
            if (!SpatialSessionIsCurrent(owner))
            {
                firing = default;
                return VnResult.VN_NOT_INITIALIZED;
            }
            if (SpatialPostIsCurrent(in publication))
                PublishResult(operation, result, logFailure: true, actionName: actionName);
            if (!SpatialSessionIsCurrent(owner))
            {
                firing = default;
                return VnResult.VN_NOT_INITIALIZED;
            }
            return result;
        }

        private void ReleaseManagedResources(ManagedFiringTable slots, int index)
        {
            slots[index].Collectible = false;
            ManagedFiring pending = slots[index];
            VnResult result = pending.Resources?.Release() ?? VnResult.VN_OK;
            if (result == VnResult.VN_OK)
            {
                pending.Source?.Release();
                slots.Return(index);
            }
            else
            {
                slots[index].Collectible = true;
                slots[index].ResourcesObserved = true;
                slots[index].LastResourcesResult = result;
            }
            if (result != VnResult.VN_OK &&
                (!pending.ResourcesObserved || pending.LastResourcesResult != result))
                ObserveResult("ActionPreparation.Release(managed)", result);
        }

        /// <summary>Use the PlaybackSessionId captured with PlayAction, even after a session restart.</summary>
        public bool TryGetActionResult(ulong sessionId, ActionFiring firing, out ManagedActionResult result)
        {
            if (sessionId != 0 && firing.IsValid)
            {
                foreach (ref readonly ManagedActionResult item in actionResults.AsSpan())
                {
                    if (item.SessionId != sessionId || item.FiringHandle != firing.Handle) continue;
                    result = item;
                    return true;
                }
            }
            result = default;
            return false;
        }

        private void CollectManagedFirings()
        {
            if (collectingManagedFirings || session == null || !session.IsActive) return;
            collectingManagedFirings = true;
            PackBootstrapSession owner = session;
            ManagedFiringTable slots = managedFirings;
            try
            {
                // Capture the last row so playback started by a listener waits until the next pass.
                int last = slots.Last;
#if HARKEN_SDK_TEST_NULL_PUMP
                managedVisitsLastPass = 0;
#endif
                for (int i = slots.First, next; i >= 0; i = next)
                {
#if HARKEN_SDK_TEST_NULL_PUMP
                    ++managedVisitsLastPass;
#endif
                    ManagedFiring pending = slots[i];
                    next = i == last ? -1 : pending.Next;
                    if (!pending.Collectible) continue;
                    if (!pending.Firing.IsValid)
                    {
                        if (pending.Resources != null) ReleaseManagedResources(slots, i);
                        if (!owner.IsActive || !ReferenceEquals(owner, session)) break;
                        continue;
                    }
                    VnResult result = pending.Firing.Query(out VnActionFiringInfo info);
                    if (result == VnResult.VN_OK &&
                        info.state != (uint)VnActionFiringState.VN_ACTION_FIRING_TERMINAL_RETAINED)
                        continue;
                    bool attemptRelease = result == VnResult.VN_OK;
                    bool publish = attemptRelease && !pending.CompletionRecorded;
                    ManagedActionResult completion = default;
                    if (publish)
                    {
                        // Save details while the handle is live. A failed release can retry this same row.
                        completion = new ManagedActionResult(slots.SessionId, pending.Firing, in info);
                        slots[i].CompletionRecorded = true;
                        if (actionResults[nextActionResult].SessionId != 0) ++EvictedActionResultCount;
                        actionResults[nextActionResult] = completion;
                        nextActionResult = (nextActionResult + 1) % ActionResultCapacity;
                    }
                    if (attemptRelease) result = pending.Firing.Release();
                    if (publish)
                    {
                        try { ActionCompleted?.Invoke(this, completion); }
                        catch (Exception error) { Debug.LogException(error, this); }
                        if (!owner.IsActive || !ReferenceEquals(owner, session)) break;
                        if (completion.StepQueryResult != VnResult.VN_OK)
                        {
                            ObserveResult("ActionFiring.QueryStep(managed)", completion.StepQueryResult);
                            if (!owner.IsActive || !ReferenceEquals(owner, session)) break;
                        }
                    }
                    if (result == VnResult.VN_OK || result == VnResult.VN_STALE_HANDLE)
                    {
                        slots[i].Firing = default;
                        ReleaseManagedResources(slots, i);
                        if (!owner.IsActive || !ReferenceEquals(owner, session)) break;
                    }
                    else
                    {
                        slots[i].Observed = true;
                        slots[i].LastResult = result;
                        slots[i].LastWasRelease = attemptRelease;
                    }
                    if (result != VnResult.VN_STALE_HANDLE &&
                        (!pending.Observed || pending.LastResult != result || pending.LastWasRelease != attemptRelease))
                        ObserveResult(attemptRelease ? "ActionFiring.Release(managed)" : "ActionFiring.Query(managed)", result);
                    // A result listener can end this session and start another one.
                    if (!owner.IsActive || !ReferenceEquals(owner, session)) break;
                }
            }
            finally { collectingManagedFirings = false; }
        }

        private void CaptureUnityAudio()
        {
            if (!suppressUnityAudio || unityAudioCaptured) return;
            previousUnityAudioPause = AudioListener.pause;
            previousUnityAudioVolume = AudioListener.volume;
            unityAudioCaptured = true;
            AudioListener.pause = true;
            AudioListener.volume = 0;
        }

        private void RestoreUnityAudio()
        {
            if (!unityAudioCaptured) return;
            AudioListener.pause = previousUnityAudioPause;
            AudioListener.volume = previousUnityAudioVolume;
            unityAudioCaptured = false;
        }

        public VnResult ConfigureBeforeStartup(
            string relativePackRoot, string relativeInitPack,
            ulong[] startupPacks, bool useNullDevice,
            bool keepAcrossScenes)
        {
            if (session != null || State == HarkenRuntimeState.Starting ||
                State == HarkenRuntimeState.Ready ||
                !IsSafeRelativePath(relativePackRoot) ||
                !IsSafeRelativePath(relativeInitPack) || startupPacks == null)
            {
                return ObserveResult(
                    "HarkenAudioSystem.ConfigureBeforeStartup",
                    VnResult.VN_INVALID_ARG);
            }
            packRoot = relativePackRoot;
            initPack = relativeInitPack;
            initPackConfigured = true;
            startupPackStableIds = (ulong[])startupPacks.Clone();
            nullDevice = useNullDevice;
            persistAcrossScenes = keepAcrossScenes;
            return ObserveResult(
                "HarkenAudioSystem.ConfigureBeforeStartup", VnResult.VN_OK);
        }

        public VnResult ConfigurePlatformBeforeStartup(string platformName)
        {
            if (session != null || State == HarkenRuntimeState.Starting || State == HarkenRuntimeState.Ready ||
                (!string.IsNullOrEmpty(platformName) && !PackPaths.IsPlatformName(platformName)))
                return ObserveResult("HarkenAudioSystem.ConfigurePlatformBeforeStartup", VnResult.VN_INVALID_ARG);
            packPlatform = platformName ?? string.Empty;
            platformConfigured = true;
            return ObserveResult("HarkenAudioSystem.ConfigurePlatformBeforeStartup", VnResult.VN_OK);
        }

        [Obsolete("Platforms are selected by name; use ConfigurePlatformBeforeStartup(platformName).")]
        public VnResult ConfigurePlatformBeforeStartup(string platformId, string platformName = null)
            => string.IsNullOrEmpty(platformId)
                ? ConfigurePlatformBeforeStartup(platformName)
                : ObserveResult("HarkenAudioSystem.ConfigurePlatformBeforeStartup", VnResult.VN_INVALID_ARG);

        public VnResult ConfigureLanguageBeforeStartup(string selectedLanguage)
        {
            if (session != null || State == HarkenRuntimeState.Starting || State == HarkenRuntimeState.Ready ||
                (!string.IsNullOrEmpty(selectedLanguage) &&
                 (!IsSafeRelativePath(selectedLanguage) || selectedLanguage.IndexOfAny(new[] { '/', '\\' }) >= 0)))
                return ObserveResult("HarkenAudioSystem.ConfigureLanguageBeforeStartup", VnResult.VN_INVALID_ARG);
            language = selectedLanguage ?? string.Empty;
            languageConfigured = true;
            return ObserveResult("HarkenAudioSystem.ConfigureLanguageBeforeStartup", VnResult.VN_OK);
        }

        public VnResult StartRuntime(string containmentRoot)
        {
            if (!TryBeginStartup(out VnResult rejection)) return rejection;
            try
            {
                if (string.IsNullOrEmpty(containmentRoot) || !IsSafeRelativePath(initPack))
                {
                    LastStartupError = "A Pack root and Init.bytes are required.";
                    return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
                }
                return StartResolvedDirectory(containmentRoot);
            }
            finally { starting = false; }
        }

        private bool MatchesConfiguredInit(string selectedPath)
            => initPack == selectedPath;

        private bool TryBeginStartup(out VnResult rejection) => TryBeginStartup(out rejection, out _);

        private bool TryBeginStartup(out VnResult rejection, out HarkenProjectSettings settings)
        {
            settings = null;
            rejection = VnResult.VN_ALREADY_INITIALIZED;
            // A nested request must not recursively publish the same failed event or acquire a second session.
            if (starting || publishingStartupResult || shuttingDown || hasPendingShutdown ||
                hostExiting || disabling || !this) return false;
            if (Instance != this || (session != null && session.IsActive))
            {
                if (session == null || !session.IsActive) State = HarkenRuntimeState.Failed;
                LastStartupError = "This audio system cannot acquire another engine session.";
                PublishStartupResult(rejection);
                return false;
            }
            if (!isActiveAndEnabled) return false;
            starting = true;
            StartWatchingOutput();
            State = HarkenRuntimeState.Starting;
            LastStartupError = string.Empty;
            settings = HarkenProjectSettings.ActiveForStartup();
            ApplyProjectStartupPolicy(settings);
            return true;
        }

        private void ApplyProjectStartupPolicy(HarkenProjectSettings settings)
        {
            if (!lifecycleConfigured)
                suppressUnityAudio = settings.SuppressUnityAudio;
            if (!languageConfigured)
                language = settings.Language;
            if (!platformConfigured)
                packPlatform = settings.PlatformName;
            if (!initPackConfigured)
                initPack = settings.InitPack;
        }

        private VnResult StartFromProjectPackDirectory(ulong outputTicket)
        {
            if (!TryBeginStartup(out VnResult rejection, out var settings)) return rejection;
            try
            {
                if (!HarkenProjectSettings.TryResolvePackDirectory(out string directory, out string error, settings))
                {
                    LastStartupError = error ?? string.Empty;
                    return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
                }
                string platformRoot = ResolvePlatformRoot(directory);
                if (string.IsNullOrEmpty(platformRoot))
                    return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
#if !UNITY_EDITOR
                if (!HarkenProjectSettings.PlayerIncludesExport(platformRoot, out string exportError, settings))
                {
                    LastStartupError = exportError ?? string.Empty;
                    return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
                }
#endif
                return StartPackDirectory(platformRoot, outputTicket);
            }
            finally { starting = false; }
        }

        private VnResult StartResolvedDirectory(string directory)
        {
            string platformRoot = ResolvePlatformRoot(directory);
            if (string.IsNullOrEmpty(platformRoot))
                return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
            return StartPackDirectory(platformRoot);
        }

        private VnResult StartPackDirectory(string platformRoot, ulong outputTicket = 0)
        {
            if (!MatchesConfiguredInit("Init.bytes"))
            {
                LastStartupError = "A Pack directory uses Init.bytes. Update the explicitly configured Init path.";
                return CompleteSessionStartup(VnResult.VN_PACK_STALE_REVISION, string.Empty);
            }
            if (startupPackStableIds != null && startupPackStableIds.Length != 0)
            {
                LastStartupError = "A Pack directory starts with Init only. Preload Actions by name with Session.PrepareActions.";
                return CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
            }
            VnResult result = CreateStartupConfig(out VnConfig config);
            if (result != VnResult.VN_OK) return CompleteSessionStartup(result, platformRoot);
            result = PackBootstrap.StartDirectory(platformRoot, language, ref config, out session, outputTicket);
            if (result == VnResult.VN_CONTENT_NOT_LOADED && session == null)
                LastStartupError = "The selected directory requires the current Init.bytes and Init.json pair. Re-export Packs with the current Studio.";
            else if (result == VnResult.VN_BAD_PACK || result == VnResult.VN_PACK_INCOMPATIBLE)
                LastStartupError = "Invalid or unsupported Pack export. Re-export with the current Studio and provide the paired .bytes and .json files.";
            return CompleteSessionStartup(result, platformRoot);
        }

        private VnConfig CreateOutputConfig()
        {
            var config = HarkenEngine.DefaultConfig();
            config.sampleRate = 48000;
            config.mixChannelLayout = (uint)VnChannelLayout.VN_CHANNEL_LAYOUT_STEREO;
            config.deviceChannelLayout = (uint)VnChannelLayout.VN_CHANNEL_LAYOUT_STEREO;
            config.deviceMode = nullDevice
                ? (uint)VnDeviceMode.VN_DEVICE_NULL
                : (uint)VnDeviceMode.VN_DEVICE_REAL;
            return config;
        }

        private VnResult CreateStartupConfig(out VnConfig config)
        {
            config = CreateOutputConfig();
            try
            {
                managedFirings = new ManagedFiringTable();
                RuntimeFaultDiagnostics.Reported -= HandleRuntimeFault;
                RuntimeFaultDiagnostics.Reported += HandleRuntimeFault;
                notificationRegistration = HarkenCallbacks.InstallNotification(
                    ref config, HandleNotification, this);
                logRegistration = HarkenCallbacks.InstallLog(
                    ref config, HandleLog, this);
                return VnResult.VN_OK;
            }
            catch (OverflowException) { return VnResult.VN_INVALID_CONFIG; }
            catch (OutOfMemoryException) { return VnResult.VN_DEVICE_ERROR; }
        }

        private VnResult CompleteSessionStartup(VnResult result, string platformRoot)
        {
            PackBootstrapSession completedSession = session;
            if (completedSession != null && completedSession.IsActive)
            {
                managedCallerSeed = 0;
                ResetSpatialSession();
                PackRootPath = platformRoot;
                State = HarkenRuntimeState.Ready;
                startupReadyPending = true;
                LastRemoteResult = VnResult.VN_OK;
                LastRemoteError = string.Empty;
#if HARKEN_ENGINE_DEV
                if (HarkenProjectSettings.CommunicationEnabled) RetryRemoteCommunication();
#endif
            }
            else
            {
                managedFirings = null;
                State = HarkenRuntimeState.Failed;
                DisposeCallbackRegistrations();
            }
            if (result == VnResult.VN_OK) LastStartupError = string.Empty;
            else if (string.IsNullOrEmpty(LastStartupError)) LastStartupError = result.ToString();
            PublishStartupResult(result, completedSession);
            if (completedSession != null && completedSession.IsActive &&
                ReferenceEquals(session, completedSession) && IsPreparationComplete)
                CaptureUnityAudio();
            return result;
        }

        private void PublishStartupResult(VnResult result, PackBootstrapSession completedSession = null)
        {
            publishingStartupResult = true;
            string error = LastStartupError;
            try
            {
                if (completedSession != null && completedSession.IsActive &&
                    ReferenceEquals(session, completedSession)) ApplyApplicationPause();
                ObserveResult("PackBootstrap.Start", result);
                if (result != VnResult.VN_OK) failed.Invoke(error);
                // Canceling asynchronous preparation cannot release this synchronous notification scope.
                PublishReady(completedSession);
            }
            finally { publishingStartupResult = false; }
        }

        private void PublishReady(PackBootstrapSession readySession)
        {
            if (readySession == null || !readySession.IsActive ||
                !ReferenceEquals(session, readySession) || !IsReady ||
                ReferenceEquals(publishingReadySession, readySession)) return;
            PackBootstrapSession previousReadySession = publishingReadySession;
            bool wasPublishingStartupResult = publishingStartupResult;
            publishingReadySession = readySession;
            try
            {
                if (startupReadyPending)
                {
                    startupReadyPending = false;
                    publishingStartupResult = true;
                    ready.Invoke();
                }
                if (readySession.IsActive && ReferenceEquals(session, readySession) && IsReady)
                    BecameReady?.Invoke(this);
            }
            finally
            {
                publishingReadySession = previousReadySession;
                publishingStartupResult = wasPublishingStartupResult;
            }
        }

        private void Awake()
        {
            if (Instance != null && Instance != this)
            {
                State = HarkenRuntimeState.Failed;
                LastOperation = "HarkenAudioSystem singleton ownership";
                LastResult = VnResult.VN_ALREADY_INITIALIZED;
                Debug.LogError("Only one active HarkenAudioSystem is allowed.", this);
                enabled = false;
                return;
            }
            Instance = this;
            ulong outputTicket = 0;
#if UNITY_STANDALONE_WIN && !UNITY_EDITOR
            if (autoInitialize && isActiveAndEnabled && !nullDevice && configuredPackSource == null)
            {
                StartWatchingOutput();
                outputTicket = HarkenEngine.BeginOutputPreparation(CreateOutputConfig());
            }
#endif
            try { InitializeOwnedComponent(outputTicket); }
            finally { HarkenEngine.CancelOutputPreparation(outputTicket); }
        }

        private void InitializeOwnedComponent(ulong outputTicket)
        {
            HarkenSpatialUpdate spatialUpdate = GetComponent<HarkenSpatialUpdate>();
            if (spatialUpdate == null) spatialUpdate = gameObject.AddComponent<HarkenSpatialUpdate>();
            spatialUpdate.hideFlags = HideFlags.HideInInspector;
            spatialUpdate.Owner = this;
            gameThreadId = Thread.CurrentThread.ManagedThreadId;
            VariableGameplay.GameThreadProbe = IsGameplayThread;
            VariableGameplay.NotifySessionChanged();
            State = HarkenRuntimeState.Stopped;
            if (persistAcrossScenes)
            {
                DontDestroyOnLoad(gameObject);
            }
            if (!autoInitialize) return;
            if (configuredPackSource != null)
            {
                StartConfiguredPackSource();
                return;
            }
#if UNITY_ANDROID && !UNITY_EDITOR
            var settings = HarkenProjectSettings.ActiveForStartup();
            ApplyProjectStartupPolicy(settings);
            string assets = Application.streamingAssetsPath;
            if (assets.StartsWith("jar:file:", StringComparison.OrdinalIgnoreCase) &&
                HarkenProjectSettings.TryResolveStreamingPackDirectory(settings.PackDirectory, assets, out var relative, out _))
            {
                string platform = string.IsNullOrEmpty(packPlatform) ? CurrentPackBasePlatform() : packPlatform;
                if (!PackPaths.IsPlatformName(platform) || !MatchesConfiguredInit("Init.bytes"))
                {
                    LastStartupError = "Invalid Android Pack platform or Init path.";
                    CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
                    return;
                }
                bool selectedExport = string.IsNullOrEmpty(packPlatform) &&
                    HarkenProjectSettings.PlayerIncludesExport(relative, out _, settings);
                if (!selectedExport && !string.Equals(Path.GetFileName(relative), platform, StringComparison.Ordinal))
                    relative += "/" + platform;
                if (!HarkenProjectSettings.PlayerIncludesExport(relative, out var error, settings))
                {
                    LastStartupError = error;
                    CompleteSessionStartup(VnResult.VN_INVALID_ARG, string.Empty);
                    return;
                }
                try
                {
                    string root = assets.TrimEnd('/') + "/" + string.Join("/", Array.ConvertAll(relative.Split('/'), Uri.EscapeDataString));
                    configuredPackSource = HarkenStreamingAssetsPackSource.Create(root, language);
                    StartConfiguredPackSource();
                }
                catch (Exception ex) when (ex is IOException || ex is InvalidDataException || ex is ArgumentException ||
                    ex is UnauthorizedAccessException)
                {
                    LastStartupError = ex.Message;
                    CompleteSessionStartup(VnResult.VN_PACK_PROVIDER_FAILED, string.Empty);
                }
                return;
            }
            StartFromProjectPackDirectory(outputTicket);
#else
            StartFromProjectPackDirectory(outputTicket);
#endif
        }

        private static bool IsSafeRelativePath(string value)
        {
            return PackPaths.IsSafeRelativePath(value);
        }

        private string ResolvePlatformRoot(string exportRoot)
        {
            if (string.IsNullOrEmpty(exportRoot)) return null;
            if (File.Exists(Path.Combine(exportRoot, "Init.json")) ||
                File.Exists(Path.Combine(exportRoot, "Init.hrp")))
                return SelectPlatformDirectory(exportRoot);
            if (!string.IsNullOrEmpty(packPlatform) && PackPaths.IsPlatformName(packPlatform))
            {
                string selected = Path.Combine(exportRoot, packPlatform);
                if (Directory.Exists(selected)) return SelectPlatformDirectory(selected);
            }
            return SelectPlatformDirectory(exportRoot);
        }

        private string SelectPlatformDirectory(string directory)
        {
            if (!string.IsNullOrEmpty(packPlatform) && (!PackPaths.IsPlatformName(packPlatform) ||
                !string.Equals(Path.GetFileName(directory.TrimEnd(Path.DirectorySeparatorChar,
                    Path.AltDirectorySeparatorChar)), packPlatform, StringComparison.Ordinal)))
            {
                LastStartupError = "The Pack directory does not match the explicitly selected platform name.";
                return null;
            }
            return directory;
        }

        public static string CurrentPackBasePlatform()
        {
            RuntimePlatform platform = Application.platform;
            if (platform == RuntimePlatform.WindowsPlayer ||
                platform == RuntimePlatform.WindowsEditor)
            {
                return "Windows";
            }
            if (platform == RuntimePlatform.OSXPlayer ||
                platform == RuntimePlatform.OSXEditor)
            {
                return "macOS";
            }
            if (platform == RuntimePlatform.LinuxPlayer || platform == RuntimePlatform.LinuxEditor)
            {
                return "Linux";
            }
            if (platform == RuntimePlatform.Android)
            {
                return "Android";
            }
            if (platform == RuntimePlatform.IPhonePlayer)
            {
                return "iOS";
            }
            return null;
        }

        public void RegisterParticipant(IHarkenRuntimeParticipant participant)
        {
            if (participant != null && !participants.Contains(participant))
            {
                participants.Add(participant);
            }
        }

        public void UnregisterParticipant(IHarkenRuntimeParticipant participant)
        {
            participants.Remove(participant);
        }

        internal void QueuePackLoad(HarkenPack pack)
        {
            if (pack != null && pack.LoadOnReady && !pack.IsLoaded &&
                !pendingPackLoads.Contains(pack))
            {
                pendingPackLoads.Add(pack);
            }
        }

        internal void CancelPackLoad(HarkenPack pack)
        {
            pendingPackLoads.Remove(pack);
        }

        internal void TakePackCleanup(Pack pack, PackBootstrapSession owner, ulong stableId, VnResult result)
        {
            if (!pack.IsValid || owner == null || !owner.IsActive || !ReferenceEquals(owner, session)) return;
            // Requests are distinct even when the session shares one native Pack handle.
            packCleanup.Add(new PackCleanup { Pack = pack, Session = owner, StableId = stableId, LastResult = result });
        }

        private void CollectPackCleanup()
        {
            if (collectingPacks) return;
            collectingPacks = true;
            try
            {
                for (int i = packCleanup.Count - 1; i >= 0; --i)
                {
                    PackCleanup pending = packCleanup[i];
                    if (!pending.Session.IsActive)
                    {
                        packCleanup.RemoveAt(i);
                        continue;
                    }
                    if (!ReferenceEquals(pending.Session, session)) continue;
                    VnResult result = pending.Session.ReleasePack(pending.StableId, pending.Pack);
                    if (result == VnResult.VN_OK || result == VnResult.VN_STALE_HANDLE)
                        packCleanup.RemoveAt(i);
                    else
                    {
                        PackCleanup updated = pending;
                        updated.LastResult = result;
                        packCleanup[i] = updated;
                    }
                    if (result != pending.LastResult) ObserveResult("Packs.UnloadPack(cleanup)", result);
                    if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                }
            }
            finally { collectingPacks = false; }
        }

        internal void TakeFiringCleanup(ActionFiring firing, PackBootstrapSession owner, uint fadeMs,
            ActionPreparation resources = null)
        {
            CollectFiringCleanup();
            if ((!firing.IsValid && resources == null) || owner == null || !owner.IsActive) return;
            foreach (FiringCleanup pending in firingCleanup)
                if (ReferenceEquals(pending.Session, owner) && (firing.IsValid
                    ? pending.Firing.Equals(firing) : ReferenceEquals(pending.Resources, resources))) return;
            // A detached component transfers both owners, including a failed preparation's remaining references.
            firingCleanup.Add(new FiringCleanup { Firing = firing, Session = owner, FadeMs = fadeMs, Resources = resources });
            CollectFiringCleanup();
        }

        private void ReleaseFiringCleanupResources(int index, FiringCleanup pending)
        {
            VnResult result = pending.Resources?.Release() ?? VnResult.VN_OK;
            if (result == VnResult.VN_OK) firingCleanup.RemoveAt(index);
            else
            {
                bool changed = !pending.ResourcesObserved || pending.LastResourcesResult != result;
                pending.ResourcesObserved = true;
                pending.LastResourcesResult = result;
                firingCleanup[index] = pending;
                if (changed) ObserveResult("ActionPreparation.Release(cleanup)", result);
            }
        }

        internal void TakeEmitterCleanup(Emitter emitter, PackBootstrapSession owner, uint fadeMs)
        {
            if (!emitter.IsValid || owner == null || !owner.IsActive || !ReferenceEquals(owner, session)) return;
            foreach (EmitterCleanup pending in emitterCleanup)
                if (ReferenceEquals(pending.Session, owner) && pending.Emitter.Handle == emitter.Handle) return;
            emitterCleanup.Add(new EmitterCleanup { Emitter = emitter, Session = owner, FadeMs = fadeMs });
            CollectEmitterCleanup();
        }

        private void CollectEmitterCleanup()
        {
            if (collectingEmitters) return;
            collectingEmitters = true;
            try
            {
                for (int i = emitterCleanup.Count - 1; i >= 0; --i)
                {
                    EmitterCleanup pending = emitterCleanup[i];
                    if (!pending.Session.IsActive) { emitterCleanup.RemoveAt(i); continue; }
                    if (!ReferenceEquals(pending.Session, session)) continue;
                    VnResult result = pending.StopAccepted ? VnResult.VN_OK : pending.Emitter.Stop(pending.FadeMs);
                    pending.StopAccepted = result == VnResult.VN_OK;
                    if (pending.StopAccepted) result = pending.Emitter.Destroy();
                    bool changed = !pending.Observed || result != pending.LastResult;
                    if (result == VnResult.VN_OK || result == VnResult.VN_STALE_HANDLE)
                    {
                        ForgetDestroyedDistanceReference(pending.Session, pending.Emitter);
                        emitterCleanup.RemoveAt(i);
                    }
                    else
                    {
                        pending.Observed = true;
                        pending.LastResult = result;
                        emitterCleanup[i] = pending;
                    }
                    if (changed) ObserveResult("Emitter.Destroy(cleanup)", result);
                    if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                }
            }
            finally { collectingEmitters = false; }
        }

        private void CollectFiringCleanup()
        {
            if (collectingFirings) return;
            collectingFirings = true;
            try
            {
                for (int i = firingCleanup.Count - 1; i >= 0; --i)
                {
                    FiringCleanup pending = firingCleanup[i];
                    if (!pending.Session.IsActive)
                    {
                        firingCleanup.RemoveAt(i);
                        continue;
                    }
                    if (!ReferenceEquals(pending.Session, session)) continue;
                    if (!pending.Firing.IsValid)
                    {
                        ReleaseFiringCleanupResources(i, pending);
                        if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                        continue;
                    }
                    VnResult result = pending.Firing.Query(out VnActionFiringInfo info);
                    if (result == VnResult.VN_STALE_HANDLE)
                    {
                        pending.Firing = default;
                        ReleaseFiringCleanupResources(i, pending);
                        if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                        continue;
                    }
                    if (result != VnResult.VN_OK) continue;
                    if (info.state == (uint)VnActionFiringState.VN_ACTION_FIRING_TERMINAL_RETAINED)
                    {
                        result = pending.Firing.Release();
                        if (result == VnResult.VN_OK || result == VnResult.VN_STALE_HANDLE)
                        {
                            pending.Firing = default;
                            ReleaseFiringCleanupResources(i, pending);
                            if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                        }
                        ObserveResult("ActionFiring.Release(cleanup)", result);
                    }
                    else if (!pending.StopAccepted)
                    {
                        result = pending.Firing.Stop(pending.FadeMs);
                        bool changed = !pending.StopObserved || pending.LastStopResult != result;
                        pending.StopAccepted = result == VnResult.VN_OK;
                        pending.StopObserved = true;
                        pending.LastStopResult = result;
                        firingCleanup[i] = pending;
                        if (changed) ObserveResult("ActionFiring.Stop(cleanup)", result);
                    }
                    // Result listeners may shut down this session and clear its pending ownership.
                    if (session == null || !session.IsActive || !ReferenceEquals(session, pending.Session)) break;
                }
            }
            finally { collectingFirings = false; }
        }

        public VnResult ObserveResult(string operation, VnResult result)
            => PublishResult(operation, result, logFailure: true);

        internal VnResult PublishResult(string operation, VnResult result, bool logFailure, string actionName = null)
        {
            string observedOperation = operation ?? string.Empty;
            LastOperation = observedOperation;
            LastResult = result;
            string message;
            if (result == VnResult.VN_OK)
            {
                if (!successMessages.TryGetValue(observedOperation, out message))
                {
                    if (successMessages.Count == SuccessMessageCacheCapacity) successMessages.Clear();
                    message = observedOperation + ": VN_OK";
                    successMessages.Add(observedOperation, message);
                }
            }
            else message = observedOperation + ": " + result;
            resultObserved.Invoke(message);
            OperationCompleted?.Invoke(this, observedOperation, result);
            if (logFailure && result != VnResult.VN_OK && result != VnResult.VN_RUNTIME_RECREATE_REQUIRED)
            {
                string detail = actionName == null ? message : Actions.Describe(result, actionName);
                Debug.LogError("Harken operation failed: " + detail, this);
            }
            return result;
        }

        private static bool IsGameplayThread()
        {
            HarkenAudioSystem owner = Instance;
            return owner != null &&
                Thread.CurrentThread.ManagedThreadId == owner.gameThreadId;
        }

        internal void AdvanceFrame()
        {
            if (advancingSpatialFrame || publishingSpatial || HarkenEngine.IsUpdating) return;
            advancingSpatialFrame = true;
            try { AdvanceFrameCore(); }
            finally { advancingSpatialFrame = false; }
        }

        private void AdvanceFrameCore()
        {
            PackBootstrapSession updatingSession = session;
            if (updatingSession == null || !updatingSession.IsActive || !ReferenceEquals(session, updatingSession))
            {
                return;
            }
            ApplyOutputChange(updatingSession);
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            VnResult spatial = spatialSources.Maintain();
            if (spatial != VnResult.VN_OK) ObserveResult("SpatialSource.Update", spatial);
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            if (IsPreparationComplete) CaptureUnityAudio();
            CollectManagedFirings();
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            CollectFiringCleanup();
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            CollectEmitterCleanup();
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            CollectPackCleanup();
            if (!updatingSession.IsActive || !ReferenceEquals(session, updatingSession)) return;
            if (IsReady && pendingPackLoads.Count != 0)
            {
                HarkenPack next = pendingPackLoads[0];
                pendingPackLoads.RemoveAt(0);
                if (next != null && next.isActiveAndEnabled && next.LoadOnReady)
                {
                    next.Load();
                }
            }
            if (!SpatialSessionIsCurrent(updatingSession)) return;
            int count = PublishSpatialFrame(out VnResult referenceResult);
            SpatialRecord[] records = spatialRecords;
            ulong revision = listenerRevision;
            ulong referenceStamp = referenceRevision;
            VnResult result = HarkenEngine.Update();
            if (!SpatialSessionIsCurrent(updatingSession)) return;
            if (result != VnResult.VN_OK)
            {
                FailRuntime("HarkenEngine.Update", result);
                return;
            }
            if (referenceResult != VnResult.VN_OK)
            {
                if (revision == listenerRevision && referenceStamp == referenceRevision)
                    ObserveResult("HarkenAudioSystem.DistanceReference", referenceResult);
                return;
            }
            for (int i = 0; i < count; ++i)
            {
                NotifySpatialRecord(in records[i], updatingSession, revision, referenceStamp);
                if (!SpatialStateIsCurrent(updatingSession, revision, referenceStamp)) return;
            }
            ObserveResult("HarkenEngine.Update", result);
        }

        private void OnApplicationPause(bool paused)
        {
#if UNITY_EDITOR
            return;
#else
            HandleApplicationPause(paused);
#endif
        }

        private void HandleApplicationPause(bool paused)
        {
            if (Instance != this || hostExiting) return;
            applicationPaused = paused;
            ApplyApplicationPause();
        }

        private void ApplyApplicationPause()
        {
            if (shuttingDown || session == null || !session.IsActive) return;
            if (applicationPaused == (State == HarkenRuntimeState.Suspended)) return;
            var owner = session;
            if (!applicationPaused) DiscardPendingOutputChange();
            var result = SetSuspended(applicationPaused);
            if (!applicationPaused && result != VnResult.VN_OK && ReferenceEquals(owner, session))
                RetryOutputAfterResumeFailure();
        }

        public VnResult SetSuspended(bool suspended)
        {
            // Explicit host lifecycle takes ownership from automatic endpoint recovery.
            outputRetry = OutputRetry.None;
            return SetSuspendedCore(suspended, notifyReady: true);
        }

        private VnResult SetSuspendedCore(bool suspended, bool notifyReady)
        {
            string operation = suspended
                ? "HarkenEngine.Suspend"
                : "HarkenEngine.Resume";
            if (session == null || !session.IsActive)
            {
                return ObserveResult(operation, VnResult.VN_NOT_INITIALIZED);
            }
            bool wasSuspended = State == HarkenRuntimeState.Suspended;
            PackBootstrapSession suspendingSession = session;
            VnResult result = suspended
                ? HarkenEngine.Suspend()
                : HarkenEngine.Resume();
            State = suspended || result != VnResult.VN_OK
                ? HarkenRuntimeState.Suspended
                : HarkenRuntimeState.Ready;
            if (!suspended && result == VnResult.VN_OK) outputRetry = OutputRetry.None;
            ObserveResult(operation, result);
            if (wasSuspended && !suspended && result == VnResult.VN_OK &&
                (notifyReady || startupReadyPending) && !starting && !publishingStartupResult)
            {
                PublishReady(suspendingSession);
            }
            return result;
        }

        public VnResult ShutdownRuntime()
            => ShutdownRuntime(null, VnResult.VN_OK);

        private VnResult ShutdownRuntime(string failureOperation, VnResult failureResult)
        {
            if (shuttingDown)
            {
                return hasPendingShutdown ? pendingShutdown.TermResult : LastResult;
            }
            shuttingDown = true;
            VariableGameplay.NotifySessionChanged();
            if (failureOperation != null)
            {
                runtimeFailureOperation = failureOperation;
                runtimeFailureResult = failureResult;
            }
            PackBootstrapSession endingSession = session;
            bool notifyParticipants = State != HarkenRuntimeState.Stopped || endingSession != null || starting;
            VnResult result;
            try
            {
                CancelPackSourceStartup();
                if (startupCoroutine != null)
                {
                    StopCoroutine(startupCoroutine);
                    startupCoroutine = null;
                    starting = false;
                }
                State = HarkenRuntimeState.ShuttingDown;
                if (notifyParticipants) NotifyShutdownParticipants();
                pendingPackLoads.Clear();

                result = session != null && session.IsActive ? session.Shutdown() : VnResult.VN_OK;
                var completion = new ShutdownCompletion
                {
                    Session = endingSession,
                    State = runtimeFailureOperation != null || result != VnResult.VN_OK
                        ? HarkenRuntimeState.Failed : HarkenRuntimeState.Stopped,
                    Operation = runtimeFailureOperation ?? "PackBootstrapSession.Shutdown",
                    Result = runtimeFailureOperation != null ? runtimeFailureResult : result,
                    TermResult = result,
                    RuntimeFailed = runtimeFailureOperation != null,
                    PublishFailure = failureOperation != null
                };
                if (session != null && session.IsActive)
                {
                    PublishShutdownResult(in completion);
                    return result;
                }
                // Native Term defers destruction while any notification callback is on its stack.
                if (endingSession != null && HarkenEngine.IsUpdating)
                {
                    pendingShutdown = completion;
                    hasPendingShutdown = true;
                    HarkenEngine.OutermostUpdateReturned += CompletePendingShutdown;
                    return result;
                }
                CompleteShutdown(in completion);
            }
            finally { if (!hasPendingShutdown) shuttingDown = false; }
            return result;
        }

        private void NotifyShutdownParticipants()
        {
            var snapshot = participants.ToArray();
            var orders = new int[snapshot.Length];
            for (int i = 0; i < snapshot.Length; ++i)
            {
                try { orders[i] = snapshot[i].ShutdownOrder; }
                catch (Exception error)
                {
                    orders[i] = int.MinValue;
                    LogParticipantError(snapshot[i], nameof(IHarkenRuntimeParticipant.ShutdownOrder), error);
                }
            }
            Array.Sort(orders, snapshot, Comparer<int>.Create((left, right) => right.CompareTo(left)));
            foreach (var participant in snapshot)
            {
                try { participant.BeforeRuntimeShutdown(); }
                catch (Exception error)
                {
                    LogParticipantError(participant, nameof(IHarkenRuntimeParticipant.BeforeRuntimeShutdown), error);
                }
            }
        }

        private void LogParticipantError(IHarkenRuntimeParticipant participant, string operation, Exception error)
        {
            Debug.LogException(new InvalidOperationException(participant.GetType().FullName + "." + operation + " failed.", error), this);
        }

        private void CompletePendingShutdown()
        {
            HarkenEngine.OutermostUpdateReturned -= CompletePendingShutdown;
            ShutdownCompletion completion = pendingShutdown;
            pendingShutdown = default;
            hasPendingShutdown = false;
            // A destroyed Unity host still owns these managed resources until native Update returns.
            CompleteShutdown(in completion);
        }

        private void CompleteShutdown(in ShutdownCompletion completion)
        {
            try
            {
                managedFirings = null;
                spatialSources.ClearEndedSession();
                ResetSpatialSession();
                firingCleanup.Clear();
                emitterCleanup.Clear();
                packCleanup.Clear();
                session = null;
                startupReadyPending = false;
                DisposeCallbackRegistrations();
                RestoreUnityAudio();
                runtimeFailureOperation = null;
                PublishShutdownResult(in completion);
            }
            finally { shuttingDown = false; }
            if (completion.Session != null)
                RuntimeEnded?.Invoke(this, completion.State, completion.Operation, completion.Result);
        }

        private void PublishShutdownResult(in ShutdownCompletion completion)
        {
            State = completion.State;
            ObserveResult("PackBootstrapSession.Shutdown", completion.TermResult);
            if (!completion.RuntimeFailed) return;
            if (this) enabled = false;
            ObserveResult(completion.Operation, completion.Result);
            if (completion.PublishFailure) failed.Invoke(completion.Operation + ": " + completion.Result);
        }

        private void FailRuntime(string operation, VnResult result)
        {
            ShutdownRuntime(operation, result);
        }

        private void DisposeCallbackRegistrations()
        {
            StopWatchingOutput();
            RuntimeFaultDiagnostics.Reported -= HandleRuntimeFault;
            notificationRegistration?.Dispose();
            notificationRegistration = null;
            logRegistration?.Dispose();
            logRegistration = null;
        }

        private void HandleNotification(
            in VnNotification notification, object state)
        {
            NotificationReceived?.Invoke(in notification, state);
        }

        private void HandleRuntimeFault(RuntimeFaultInfo info)
        {
            Debug.LogError(info.Category == VnRuntimeFaultCategory.VN_RUNTIME_FAULT_NONE
                ? "Runtime recreation required; fault details unavailable."
                : info.ToString(), this);
            RuntimeRecreationRequired?.Invoke(this, info);
        }

        private void HandleLog(uint level, uint code, string text, object state)
        {
            if (code == VnConstants.VN_LOG_RUNTIME_RECREATE_REQUIRED)
            {
                RuntimeFaultDiagnostics.ObserveResult(VnResult.VN_RUNTIME_RECREATE_REQUIRED);
                return;
            }
            string message = "[Harken " + level + "/" + code + "] " + text;
            switch ((VnLogLevel)level)
            {
                case VnLogLevel.VN_LOG_WARN:
                    Debug.LogWarning(message, this);
                    break;
                case VnLogLevel.VN_LOG_ERROR:
                    Debug.LogError(message, this);
                    break;
                default:
                    Debug.Log(message, this);
                    break;
            }
        }

        private void OnDisable()
        {
            disabling = true;
            try
            {
                // GameObject deactivation stops coroutines without guaranteeing iterator cleanup.
                // Disabling only this component leaves its coroutine running in Unity.
                if (packSourceStartup != null || (shutdownWhenDisabled && session != null && session.IsActive) ||
                    (!gameObject.activeInHierarchy && startupCoroutine != null))
                    ShutdownRuntime();
            }
            finally { disabling = false; }
        }

        private void OnDestroy()
        {
            HarkenSpatialUpdate spatialUpdate = GetComponent<HarkenSpatialUpdate>();
            if (spatialUpdate != null && ReferenceEquals(spatialUpdate.Owner, this)) spatialUpdate.Owner = null;
            hostExiting = true;
            if (Instance == this)
            {
                try { ShutdownRuntime(); }
                finally
                {
                    StopWatchingOutput();
                    VariableGameplay.GameThreadProbe = null;
                    Instance = null;
                }
            }
        }

        private void OnApplicationQuit()
        {
            hostExiting = true;
            if (Instance == this)
            {
                ShutdownRuntime();
            }
        }
    }
}
