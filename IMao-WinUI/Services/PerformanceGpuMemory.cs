#nullable enable
using System;
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

// QueryVideoMemoryInfo reports the calling process. The child makes its own
// query. No system-wide list of processes or GPU activity is collected.
internal static class PerformanceGpuMemory
{
    [DllImport("dxgi.dll", ExactSpelling = true)]
    private static extern int CreateDXGIFactory1(in Guid iid, out IntPtr factory);

    [StructLayout(LayoutKind.Sequential)]
    private struct Usage { public ulong Budget, Current, Available, Reserved; }

    // Native DXGI_ADAPTER_DESC1 layout on the supported x64 host.
    [StructLayout(LayoutKind.Explicit, Size = 312)]
    private struct Description { [FieldOffset(304)] public uint Flags; }

    private delegate int Enumerate(IntPtr factory, uint index, out IntPtr adapter);
    private delegate int Describe(IntPtr adapter, out Description description);
    private delegate int Query(IntPtr adapter, uint node, uint segment, out Usage usage);

    private static T Method<T>(IntPtr instance, int slot) where T : Delegate =>
        Marshal.GetDelegateForFunctionPointer<T>(Marshal.ReadIntPtr(Marshal.ReadIntPtr(instance), IntPtr.Size * slot));

    public static object Read()
    {
        const int notFound = unchecked((int)0x887A0002);
        if (!Environment.Is64BitProcess || !OperatingSystem.IsWindows()) return new { error = 50 };
        try
        {
            var factoryId = new Guid("770aae78-f26f-4dba-a829-253c83d1b387");
            var adapterId = new Guid("645967A4-1392-4310-A798-8053CE3E93FD");
            int status = CreateDXGIFactory1(in factoryId, out var factory);
            if (status < 0) return new { error = status };
            try
            {
                long local = 0, nonLocal = 0;
                int adapters = 0, error = 0;
                var next = Method<Enumerate>(factory, 12); // IDXGIFactory1::EnumAdapters1
                for (uint index = 0; index < 32; index++)
                {
                    status = next(factory, index, out var item);
                    if (status == notFound) break;
                    if (status < 0) { error = status; break; }
                    try
                    {
                        if (Method<Describe>(item, 10)(item, out var info) >= 0 && (info.Flags & 2) != 0) continue;
                        status = Marshal.QueryInterface(item, ref adapterId, out var adapter);
                        if (status < 0) { error = status; continue; }
                        try
                        {
                            var query = Method<Query>(adapter, 14); // IDXGIAdapter3::QueryVideoMemoryInfo
                            if ((status = query(adapter, 0, 0, out var a)) < 0 ||
                                (status = query(adapter, 0, 1, out var b)) < 0) { error = status; continue; }
                            local += checked((long)a.Current);
                            nonLocal += checked((long)b.Current);
                            adapters++;
                        }
                        finally { Marshal.Release(adapter); }
                    }
                    finally { Marshal.Release(item); }
                }
                if (adapters == 0) return new { error = error != 0 ? error : notFound };
                return new { adapters, local, nonLocal, error };
            }
            finally { Marshal.Release(factory); }
        }
        catch (Exception ex) { return new { error = ex.HResult }; }
    }
}
