#nullable enable
using Microsoft.Win32.SafeHandles;
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

// Query only our own working set and the handle returned by Process.Start for our child.
// PSAPI_WORKING_SET_BLOCK packs the virtual page and the protection/share bits into one word.
internal sealed class PerformanceMemoryPages
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Region
    {
        public nuint Base, AllocationBase;
        public uint AllocationProtect, PartitionAndAlignment;
        public nuint Size;
        public uint State, Protect, Type;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Counters
    {
        public uint Size, Faults;
        public nuint PeakWorking, Working, PeakPaged, Paged, PeakNonPaged, NonPaged, PageFile, PeakPageFile, Commit;
    }

    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool QueryWorkingSet(SafeProcessHandle process, [Out] ulong[] data, uint size);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern nuint VirtualQueryEx(SafeProcessHandle process, nuint address, out Region region, nuint size);
    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool GetProcessMemoryInfo(SafeProcessHandle process, out Counters counters, uint size);

    [DllImport("psapi.dll", EntryPoint = "GetMappedFileNameW", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint GetMappedFileName(SafeProcessHandle process, nuint address, [Out] char[] name, uint capacity);
    private readonly char[] name = new char[1024];

    // MappedDescriptorStorage creates delete-on-close imd-<32 hex>.tmp files.
    // Classify locally, retain no names or addresses. Some mapped sections have no file.
    private bool? IsDescriptor(SafeProcessHandle process, nuint address)
    {
        var length = GetMappedFileName(process, address, name, (uint)name.Length);
        if (length == 0 || length >= name.Length) return null;
        ReadOnlySpan<char> path = name.AsSpan(0, (int)length);
        var file = path[(path.LastIndexOf('\\') + 1)..];
        if (file.Length != 40 || !file.StartsWith("imd-", StringComparison.OrdinalIgnoreCase) ||
            !file.EndsWith(".tmp", StringComparison.OrdinalIgnoreCase)) return false;
        foreach (var ch in file[4..36]) if (!Uri.IsHexDigit(ch)) return false;
        return true;
    }

    // Reuse one buffer across both processes. Cap at 4 MiB even for a runaway process.
    private ulong[] blocks = new ulong[65536];
    public int BufferBytes => blocks.Length * sizeof(ulong);
    public static (long working, long commit, long peak) Totals(SafeProcessHandle process)
    {
        if (!GetProcessMemoryInfo(process, out var data, (uint)Marshal.SizeOf<Counters>()))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return ((long)data.Working, (long)data.Commit, (long)data.PeakWorking);
    }

    public object Read(SafeProcessHandle process)
    {
        if (!Environment.Is64BitProcess || Environment.SystemPageSize != 4096) throw new PlatformNotSupportedException();
        while (!QueryWorkingSet(process, blocks, (uint)BufferBytes))
        {
            int error = Marshal.GetLastWin32Error();
            if (error != 24 || blocks.Length >= 524288) throw new Win32Exception(error);
            blocks = new ulong[blocks.Length * 2];
        }
        int count = checked((int)blocks[0]);
        Array.Sort(blocks, 1, count);
        long unshared = 0, shareable = 0, image = 0, mapped = 0, heapAndStacks = 0, unknown = 0;
        long descriptorResident = 0, unnamedMapped = 0;
        bool? descriptor = false;
        nuint end = 0;
        uint type = 0;
        int queryError = 0;
        var size = (nuint)Marshal.SizeOf<Region>();
        for (int i = 1; i <= count; i++)
        {
            var entry = blocks[i];
            if ((entry & 0x100) == 0) unshared += 4096;
            else shareable += 4096;
            nuint address = (nuint)(entry & ~4095UL);
            if (address >= end)
            {
                // Pages can leave the working set during the walk. Attribute unknowns explicitly.
                if (VirtualQueryEx(process, address, out var region, size) == 0)
                {
                    queryError = Marshal.GetLastWin32Error();
                    type = 0;
                    end = address + 4096;
                }
                else
                {
                    type = region.State == 0x1000 ? region.Type : 0;
                    end = region.Base + region.Size;
                    if (type == 0x40000) descriptor = IsDescriptor(process, address);
                }
            }
            switch (type)
            {
                case 0x1000000: image += 4096; break;
                case 0x40000:
                    mapped += 4096;
                    if (descriptor == true) descriptorResident += 4096;
                    if (descriptor == null) unnamedMapped += 4096;
                    break;
                case 0x20000: heapAndStacks += 4096; break;
                default: unknown += 4096; break;
            }
        }
        return new { @private = unshared, shareable, image, mapped, descriptorResident, unnamedMapped, heapAndStacks, unknown, queryError };
    }
}
