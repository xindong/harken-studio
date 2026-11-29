using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Harken;

namespace Harken.Test
{
    internal static class ActionLanguageContract
    {
        private static VnConfig Config()
        {
            var config = HarkenEngine.DefaultConfig();
            config.deviceMode = (uint)VnDeviceMode.VN_DEVICE_NULL;
            return config;
        }
        private static void Check(bool condition, string message)
        { if (!condition) throw new InvalidOperationException(message); }
        private static void Ok(VnResult result, string message) => Check(result == VnResult.VN_OK, message + ": " + result);
        // The Engine-only gate has no Studio installation. Verify its public admission contract:
        // selecting a directory member with a stale content handle must never post another copy.
        public static unsafe void CheckNativeAdmission()
        {
            const string name = "PlayVoice";
            byte* key = stackalloc byte[129];
            for (int i = 0; i < name.Length; ++i) key[i] = (byte)name[i];
            key[name.Length] = 0;
            VnResidentDirectoryMemberV1 row = default;
            fixed (char* chars = name)
            {
                var desc = new VnNamedResidentPostV1
                {
                    structSize = (uint)sizeof(VnNamedResidentPostV1), keys = (IntPtr)key, keyCapacity = 129,
                    name = (IntPtr)chars, nameUnits = (uint)name.Length, rows = (IntPtr)(&row), rowCount = 1,
                    initHandle = 1, setRevision = 1
                };
                var result = HarkenNative.Vn_PostNamedResidentActionV1(desc, out ulong firing);
                Check(result == VnResult.VN_STALE_HANDLE && firing == 0,
                    "selected stale language content returned " + result + ", firing " + firing);
            }
            Console.WriteLine("[Action language] Native selected-content admission PASS.");
        }

        public static void Run(string directory)
        {
            using var context = new ControlContext();
            context.Run(() => IndependentActionLanguage(directory));
            Console.WriteLine("[Action language] Independent selection, rollback and session reset PASS.");
        }

        private static async Task IndependentActionLanguage(string directory)
        {
            foreach (bool asynchronous in new[] { false, true })
            {
                var reads = new List<string>();
                bool fail = false;
                byte[] Reader(string path)
                {
                    reads.Add(path);
                    if (fail && path == "Japanese/PlayVoice.json") return Encoding.UTF8.GetBytes("{");
                    string file = Path.Combine(directory, path);
                    return File.Exists(file) ? File.ReadAllBytes(file) : null;
                }
                var source = asynchronous ? PackSource.FromAsyncReader(async (path, token) =>
                    { await Task.Yield(); return Reader(path); }, "English") : PackSource.FromReader(Reader, "English");
                var config = Config();
                config.maxResidentDefinitionBytes = 64 * 1024 * 1024;
                var start = await PackBootstrap.StartAsync(source, config);
                Ok(start.Result, "independent Init");
                using (var session = start.Session)
                {
                    var ready = await session.PrepareActionsAsync(new[] { "PlayVoiceCaller", "PlayVoice" }, session.ProjectId);
                    Ok(ready.Result, "independent shared Sound preparation");
                    Ok(Actions.Resolve("PlayVoiceCaller", out ActionResolved a), "independent A resolve");
                    Ok(Actions.Resolve("PlayVoice", out ActionResolved b), "independent B resolve");
                    Ok(Actions.Post(in b, Emitter.None, 1, out ActionFiring old), "B root resolves its own copy");
                    ulong revision = session.SetRevision;
                    fail = true;
                    Check(await session.SetActionLanguageAsync("PlayVoice", "Japanese") == VnResult.VN_BAD_PACK, "independent failed replacement");
                    Check(session.SetRevision == revision && ready.Preparation.IsPrepared, "independent rollback retains requests");
                    Ok(Actions.Post(in b, Emitter.None, 2, out _), "failed replacement retains B resolved token");
                    fail = false; reads.Clear();
                    Ok(await session.SetActionLanguageAsync("PlayVoice", "Japanese"), "independent B language switch");
                    Check(!reads.Exists(path => path.Contains("PlayVoiceCaller")), "local switch reads only B");
                    Check(session.Language == "English" && ready.Preparation.IsPrepared, "A global language and requests unchanged");
                    Ok(old.Query(out _), "old B firing remains owned");
                    Ok(Actions.Resolve("PlayVoiceCaller", out a), "unchanged A resolve");
                    Ok(Actions.Resolve("PlayVoice", out b), "new B resolve");
                    Ok(Actions.Post(in a, Emitter.None, 3, out _), "A still uses original copy");
                    Ok(Actions.Post(in b, Emitter.None, 4, out _), "resolved B uses changed copy despite A nested copy");
                    Ok(Actions.Post("PlayVoice", Emitter.None, 5, out _), "named B uses changed copy");
                    Ok(Actions.Post(b.ActionId, Emitter.None, 6, out _), "numeric B uses its root owner");
                    revision = session.SetRevision;
                    Ok(await session.SetLanguageAsync("English"), "session-wide reset to English");
                    Check(session.SetRevision != revision, "reset replaces the localized Action");
                    Ok(ready.Preparation.Release(), "independent requests release");
                }
            }
        }

        private sealed class ControlContext : SynchronizationContext, IDisposable
        {
            private readonly BlockingCollection<Action> queue = new BlockingCollection<Action>();
            public override void Post(SendOrPostCallback callback, object state) => queue.Add(() => callback(state));
            internal void Run(Func<Task> operation)
            {
                SynchronizationContext previous = Current;
                SetSynchronizationContext(this);
                try
                {
                    Task task = operation();
                    while (!task.IsCompleted)
                    {
                        if (!queue.TryTake(out Action next, 30000)) throw new TimeoutException("Control-context task stalled.");
                        next();
                    }
                    task.GetAwaiter().GetResult();
                }
                finally { SetSynchronizationContext(previous); }
            }
            public void Dispose() => queue.Dispose();
        }
    }
}
