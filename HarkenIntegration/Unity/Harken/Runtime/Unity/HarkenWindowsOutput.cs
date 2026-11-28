using System;
using UnityEngine;
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
using System.Runtime.InteropServices;
using System.Threading;
#endif

namespace Harken.Unity
{
    public partial class HarkenAudioSystem
    {
        private enum OutputRetry { None, Endpoint, HostResume }
        private OutputRetry outputRetry;
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
        private WindowsOutputNotifications outputNotifications;
        private double nextOutputRetry;
#endif

        private void StartWatchingOutput()
        {
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
            if (nullDevice || outputNotifications != null) return;
            try { outputNotifications = WindowsOutputNotifications.Open(); }
            catch (Exception error) { Debug.LogException(error, this); }
#endif
        }

        private void StopWatchingOutput()
        {
            outputRetry = OutputRetry.None;
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
            var watcher = outputNotifications;
            outputNotifications = null;
            watcher?.Dispose();
#endif
        }

        private void DiscardPendingOutputChange()
        {
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
            // Resume opens the current default and already covers notifications received while paused.
            outputNotifications?.Consume();
#endif
        }

        private void RetryOutputAfterResumeFailure()
        {
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
            if (outputNotifications == null) return;
            outputRetry = OutputRetry.HostResume;
            nextOutputRetry = Time.realtimeSinceStartupAsDouble + 1.0;
#endif
        }

        private void ApplyOutputChange(PackBootstrapSession owner)
        {
#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
            var watcher = outputNotifications;
            if (watcher == null || applicationPaused || hostExiting || shuttingDown) return;
            bool changed = watcher.Consume();
            if (!changed && (outputRetry == OutputRetry.None || Time.realtimeSinceStartupAsDouble < nextOutputRetry)) return;
            if (IsReady)
            {
                outputRetry = OutputRetry.Endpoint;
                SetSuspendedCore(true, notifyReady: false);
            }
            // Result listeners can explicitly suspend the host or replace the session.
            if (outputRetry == OutputRetry.None || !ReferenceEquals(owner, session) || !owner.IsActive ||
                applicationPaused || hostExiting || shuttingDown) return;
            nextOutputRetry = Time.realtimeSinceStartupAsDouble + 1.0;
            SetSuspendedCore(false, notifyReady: outputRetry == OutputRetry.HostResume);
#endif
        }
    }

#if UNITY_EDITOR_WIN || (UNITY_STANDALONE_WIN && !UNITY_EDITOR)
    // The WASAPI callback only marks work; native device reconstruction belongs to the Unity thread.
    [ComVisible(true), ClassInterface(ClassInterfaceType.None)]
    internal sealed class WindowsOutputNotifications : IWindowsEndpointNotifications, IDisposable
    {
        private IWindowsDeviceEnumerator enumerator;
        private int changed;

        internal static WindowsOutputNotifications Open()
        {
            var watcher = new WindowsOutputNotifications();
            var classId = new Guid("BCDE0395-E52F-467C-8E3D-C4579291692E");
            var interfaceId = typeof(IWindowsDeviceEnumerator).GUID;
            Marshal.ThrowExceptionForHR(CoCreateInstance(ref classId, IntPtr.Zero, 1, ref interfaceId, out watcher.enumerator));
            try { Marshal.ThrowExceptionForHR(watcher.enumerator.RegisterEndpointNotificationCallback(watcher)); }
            catch { Marshal.ReleaseComObject(watcher.enumerator); throw; }
            return watcher;
        }

        internal bool Consume() => Interlocked.Exchange(ref changed, 0) != 0;

        public int OnDefaultDeviceChanged(int flow, int role, IntPtr deviceId)
        {
            // eRender / eConsole is the endpoint opened by the Runtime.
            if (flow == 0 && role == 0) Interlocked.Exchange(ref changed, 1);
            return 0;
        }

        public int OnDeviceStateChanged(IntPtr id, uint state) => 0;
        public int OnDeviceAdded(IntPtr id) => 0;
        public int OnDeviceRemoved(IntPtr id) => 0;
        public int OnPropertyValueChanged(IntPtr id, WindowsPropertyKey key) => 0;

        public void Dispose()
        {
            if (enumerator == null) return;
            try { enumerator.UnregisterEndpointNotificationCallback(this); }
            finally { Marshal.ReleaseComObject(enumerator); enumerator = null; }
        }

        [DllImport("ole32.dll", ExactSpelling = true)]
        private static extern int CoCreateInstance(ref Guid clsid, IntPtr outer, uint context, ref Guid iid,
            [MarshalAs(UnmanagedType.Interface)] out IWindowsDeviceEnumerator enumerator);
    }

    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    internal interface IWindowsDeviceEnumerator
    {
        [PreserveSig] int EnumAudioEndpoints(int flow, uint states, out IntPtr devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out IntPtr device);
        [PreserveSig] int GetDevice(IntPtr id, out IntPtr device);
        [PreserveSig] int RegisterEndpointNotificationCallback([MarshalAs(UnmanagedType.Interface)] IWindowsEndpointNotifications callback);
        [PreserveSig] int UnregisterEndpointNotificationCallback([MarshalAs(UnmanagedType.Interface)] IWindowsEndpointNotifications callback);
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct WindowsPropertyKey
    {
        internal Guid formatId;
        internal uint propertyId;
    }

    [ComImport, ComVisible(true), Guid("7991EEC9-7E89-4D85-8390-6C703CEC60C0"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    internal interface IWindowsEndpointNotifications
    {
        [PreserveSig] int OnDeviceStateChanged(IntPtr id, uint state);
        [PreserveSig] int OnDeviceAdded(IntPtr id);
        [PreserveSig] int OnDeviceRemoved(IntPtr id);
        [PreserveSig] int OnDefaultDeviceChanged(int flow, int role, IntPtr deviceId);
        [PreserveSig] int OnPropertyValueChanged(IntPtr id, WindowsPropertyKey key);
    }
#endif
}
