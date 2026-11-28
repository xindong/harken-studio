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
        public static void Run()
        {
            using var context = new ControlContext();
            context.Run(IndependentActionLanguage);
            Console.WriteLine("[Action language] Independent selection, rollback and session reset PASS.");
        }

        private static async Task IndependentActionLanguage()
        {
            string directory = Path.Combine(AppContext.BaseDirectory, "Fixtures", "IndependentActionLanguages");
            foreach (bool asynchronous in new[] { false, true })
            {
                var reads = new List<string>();
                bool fail = false;
                byte[] Reader(string path)
                {
                    reads.Add(path);
                    if (fail && path == "English/Play_B.json") return Encoding.UTF8.GetBytes("{");
                    string file = Path.Combine(directory, path);
                    return File.Exists(file) ? File.ReadAllBytes(file) : null;
                }
                var source = asynchronous ? PackSource.FromAsyncReader(async (path, token) =>
                    { await Task.Yield(); return Reader(path); }) : PackSource.FromReader(Reader);
                var config = Config();
                config.maxResidentDefinitionBytes = 64 * 1024 * 1024;
                var start = await PackBootstrap.StartAsync(source, config);
                Ok(start.Result, "independent Init");
                using (var session = start.Session)
                {
                    var ready = await session.PrepareActionsAsync(new[] { "Play_A", "Play_B" }, session.ProjectId);
                    Ok(ready.Result, "independent shared Sound preparation");
                    Ok(Actions.Resolve("Play_A", out ActionResolved a), "independent A resolve");
                    Ok(Actions.Resolve("Play_B", out ActionResolved b), "independent B resolve");
                    Ok(Actions.Post(in b, Emitter.None, 1, out ActionFiring old), "B root resolves its own copy");
                    ulong revision = session.SetRevision;
                    fail = true;
                    Check(await session.SetActionLanguageAsync("Play_B", "English") == VnResult.VN_BAD_PACK, "independent failed replacement");
                    Check(session.SetRevision == revision && ready.Preparation.IsPrepared, "independent rollback retains requests");
                    Ok(Actions.Post(in b, Emitter.None, 2, out _), "failed replacement retains B resolved token");
                    fail = false; reads.Clear();
                    Ok(await session.SetActionLanguageAsync("Play_B", "English"), "independent B language switch");
                    Check(!reads.Exists(path => path.Contains("Play_A")), "local switch reads only B");
                    Check(session.Language == string.Empty && ready.Preparation.IsPrepared, "A global language and requests unchanged");
                    Ok(old.Query(out _), "old B firing remains owned");
                    Ok(Actions.Resolve("Play_A", out a), "unchanged A resolve");
                    Ok(Actions.Resolve("Play_B", out b), "new B resolve");
                    Ok(Actions.Post(in a, Emitter.None, 3, out _), "A still uses original copy");
                    Ok(Actions.Post(in b, Emitter.None, 4, out _), "resolved B uses changed copy despite A nested copy");
                    Ok(Actions.Post("Play_B", Emitter.None, 5, out _), "named B uses changed copy");
                    Ok(Actions.Post(b.ActionId, Emitter.None, 6, out _), "numeric B uses its root owner");
                    revision = session.SetRevision;
                    Ok(await session.SetLanguageAsync(string.Empty), "session-wide reset to generic");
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
