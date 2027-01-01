#nullable enable
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    // 自定义合成帧通知消息（普通投递优先级，不被 WM_MOUSEMOVE / WM_PAINT 饿死，且桌面 WinUI 与轻量后台消息泵通用）。
    private const uint WmAppMotionFrame = 0x8001;
    // 工作线程异常退出时的主动兜底通知消息，确保正在进行中的高度过渡或滚轮动效无需等下次用户输入即可切回定时器。
    private const uint WmAppMotionFallback = 0x8002;

    // 统一高精度动画帧调度器：
    // 1) Win11 优先在独立等待线程监听 DCompositionWaitForCompositorClock，原生对齐显示器真实 VSync（60/120/144/165Hz）；
    // 2) Win10、熄屏遮挡或无交互私有桌面自动降级为高精度可等待定时器（16.67ms QPC 绝对节拍，零累积漂移）；
    // 3) 同一时刻队列中最多保留一条待处理帧消息（仅由 UI 线程消费或投递失败时释放许可，杜绝跨轮重复投递）；
    // 4) 线程启动后所有内核等待句柄均由工作线程在退出 finally 块内独占释放，避免超时退出时跨线程关闭在用句柄。
    private sealed class MotionFramePacer : IDisposable
    {
        private const uint WaitObject0 = 0x00000000u;
        private const uint WaitFailed = 0xFFFFFFFFu;
        private const uint Infinite = 0xFFFFFFFFu;
        private const uint CreateWaitableTimerHighResolution = 0x00000002u;
        private const uint TimerAllAccess = 0x001F0003u;

        // 默认回退刷新周期（60Hz ≈ 16.6667ms，仅当合成器时钟不可用时启用）。
        private static readonly long FallbackPeriodTicks = Math.Max(1, Stopwatch.Frequency / 60);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        private delegate uint WaitCompositorClockDelegate(uint count, nint[] handles, uint timeoutInMs);

        private static readonly Lazy<WaitCompositorClockDelegate?> CompositorClockWait = new(ResolveCompositorClock);

        private readonly nint hwnd;
        private readonly object stateLock = new();
        private nint wakeEvent;
        private nint stopEvent;
        private nint waitTimer;
        private Thread? worker;
        private int workerExited;
        private int workerFailed;
        private int running;
        private int framePending;
        private int disposed;

        public MotionFramePacer(nint hwnd)
        {
            this.hwnd = hwnd;
        }

        public bool IsRunning => Volatile.Read(ref running) != 0;
        public bool IsHealthy => Volatile.Read(ref disposed) == 0 &&
            Volatile.Read(ref workerFailed) == 0 && Volatile.Read(ref workerExited) == 0;

        public bool Start()
        {
            if (Volatile.Read(ref disposed) != 0 || hwnd == 0) return false;
            lock (stateLock)
            {
                if (Volatile.Read(ref disposed) != 0 || Volatile.Read(ref workerFailed) != 0) return false;
                if (worker == null)
                {
                    if (!StartWorkerLocked()) return false;
                }
                else if (Volatile.Read(ref workerExited) != 0)
                {
                    return false;
                }
                if (Interlocked.Exchange(ref running, 1) == 0 && wakeEvent != 0)
                    SetEvent(wakeEvent);
                return true;
            }
        }

        public void Stop()
        {
            Volatile.Write(ref running, 0);
        }

        // UI 线程在收到 WmAppMotionFrame 时调用，释放下一次帧投递许可。
        public void AcknowledgeFrame() => Interlocked.Exchange(ref framePending, 0);

        public void Dispose()
        {
            if (Interlocked.Exchange(ref disposed, 1) != 0) return;
            Volatile.Write(ref running, 0);
            Thread? thread;
            lock (stateLock)
            {
                if (stopEvent != 0) SetEvent(stopEvent);
                thread = worker;
                // 若工作线程尚未启动成功，则在锁内直接清理可能残留的句柄；已启动线程由其自身 finally 独占关闭句柄。
                if (thread == null)
                    CloseOwnedHandlesLocked();
            }
            if (thread != null && thread.IsAlive)
                thread.Join(500);
        }

        private bool StartWorkerLocked()
        {
            nint wake = CreateEventW(0, false, false, null);
            nint stop = CreateEventW(0, true, false, null);
            if (wake == 0 || stop == 0)
            {
                CloseKernelHandle(ref wake);
                CloseKernelHandle(ref stop);
                Volatile.Write(ref workerFailed, 1);
                return false;
            }
            // 优先申请高精度可等待定时器（Win10 1803+），旧系统退回标准可等待定时器。
            nint timer = CreateWaitableTimerExW(0, null, CreateWaitableTimerHighResolution, TimerAllAccess);
            if (timer == 0)
                timer = CreateWaitableTimerExW(0, null, 0, TimerAllAccess);

            wakeEvent = wake;
            stopEvent = stop;
            waitTimer = timer;
            Volatile.Write(ref workerExited, 0);

            try
            {
                var thread = new Thread(() => Loop(stop, wake, timer))
                {
                    IsBackground = true,
                    Name = "IMao.ToolsFramePacer"
                };
                worker = thread;
                thread.Start();
                return true;
            }
            catch
            {
                worker = null;
                Volatile.Write(ref workerFailed, 1);
                CloseOwnedHandlesLocked();
                return false;
            }
        }

        private void CloseOwnedHandlesLocked()
        {
            CloseKernelHandle(ref waitTimer);
            CloseKernelHandle(ref wakeEvent);
            CloseKernelHandle(ref stopEvent);
        }

        private void Loop(nint stopHandle, nint wakeHandle, nint timerHandle)
        {
            bool abnormalExit = false;
            try
            {
                nint[] idleHandles = [stopHandle, wakeHandle];
                nint[] stopOnly = [stopHandle];
                nint[] timerHandles = timerHandle != 0 ? [stopHandle, timerHandle] : stopOnly;
                var waitClock = CompositorClockWait.Value;
                bool useCompositorClock = waitClock != null;
                bool permanentClockDisabled = !useCompositorClock;
                int tempClockFailures = 0;
                int rapidClockCount = 0;
                long nextFallbackDeadline = 0;

                while (Volatile.Read(ref disposed) == 0)
                {
                    if (Volatile.Read(ref running) == 0)
                    {
                        rapidClockCount = 0;
                        nextFallbackDeadline = 0;
                        // 临时超时或熄屏遮挡（含 STATUS_GRAPHICS_PRESENT_OCCLUDED）回退后，下一轮动画允许重新探测合成器时钟。
                        if (!permanentClockDisabled && tempClockFailures < 3)
                            useCompositorClock = waitClock != null;
                        uint idleWait = WaitForMultipleObjects((uint)idleHandles.Length, idleHandles, false, Infinite);
                        if (idleWait == WaitObject0) break;
                        if (idleWait == WaitFailed)
                        {
                            abnormalExit = true;
                            break;
                        }
                        continue;
                    }

                    bool signaledStop = false;
                    if (useCompositorClock && waitClock != null)
                    {
                        long before = Stopwatch.GetTimestamp();
                        // 正常显示器（>=30Hz）VSync 必在 33ms 内到达；45ms 超时或遮挡状态立即回退定时器节拍。
                        uint r = waitClock(1, stopOnly, 45);
                        if (r == WaitObject0)
                        {
                            signaledStop = true;
                        }
                        else if (r == WaitObject0 + 1)
                        {
                            double waitMs = Stopwatch.GetElapsedTime(before).TotalMilliseconds;
                            if (waitMs < 1.0)
                            {
                                // 防护虚拟桌面空转立即返回：连续 4 次不足 1ms 则永久切换高精度定时器。
                                if (++rapidClockCount >= 4)
                                {
                                    useCompositorClock = false;
                                    permanentClockDisabled = true;
                                    nextFallbackDeadline = 0;
                                }
                            }
                            else
                            {
                                rapidClockCount = 0;
                                tempClockFailures = 0;
                            }
                        }
                        else if (r == WaitFailed)
                        {
                            useCompositorClock = false;
                            permanentClockDisabled = true;
                            nextFallbackDeadline = 0;
                        }
                        else
                        {
                            // 覆盖 WAIT_TIMEOUT、STATUS_GRAPHICS_PRESENT_OCCLUDED 等临时不可用状态：先切定时器，最多容忍 3 轮重探。
                            useCompositorClock = false;
                            if (++tempClockFailures >= 3) permanentClockDisabled = true;
                            nextFallbackDeadline = 0;
                        }
                    }
                    else
                    {
                        long now = Stopwatch.GetTimestamp();
                        if (nextFallbackDeadline == 0)
                        {
                            nextFallbackDeadline = now + FallbackPeriodTicks;
                        }
                        else
                        {
                            nextFallbackDeadline += FallbackPeriodTicks;
                            if (nextFallbackDeadline < now)
                                nextFallbackDeadline = now + FallbackPeriodTicks;
                        }

                        long remainTicks = Math.Max(0, nextFallbackDeadline - now);
                        double remainMs = remainTicks * 1000.0 / Stopwatch.Frequency;
                        if (timerHandle != 0 && remainMs > 0.25)
                        {
                            // 相对 100ns 负值等待（至少 1ms 避免 0 忙等），同时监听 stopHandle 秒级退出。
                            long due100Ns = -Math.Max(10_000L, (long)Math.Round(remainMs * 10_000.0));
                            if (SetWaitableTimer(timerHandle, ref due100Ns, 0, 0, 0, false))
                            {
                                uint wr = WaitForMultipleObjects((uint)timerHandles.Length, timerHandles, false, 50);
                                if (wr == WaitObject0) signaledStop = true;
                                else if (wr == WaitFailed) { abnormalExit = true; signaledStop = true; }
                            }
                            else
                            {
                                uint wr = WaitForMultipleObjects(1, stopOnly, false, (uint)Math.Clamp((int)Math.Ceiling(remainMs), 1, 50));
                                if (wr == WaitObject0) signaledStop = true;
                                else if (wr == WaitFailed) { abnormalExit = true; signaledStop = true; }
                            }
                        }
                        else
                        {
                            uint wr = WaitForMultipleObjects(1, stopOnly, false, (uint)Math.Clamp((int)Math.Ceiling(remainMs), 1, 50));
                            if (wr == WaitObject0) signaledStop = true;
                            else if (wr == WaitFailed) { abnormalExit = true; signaledStop = true; }
                        }
                    }

                    if (signaledStop || Volatile.Read(ref disposed) != 0) break;
                    if (Volatile.Read(ref running) == 0) continue;

                    // 合并帧投递：若上一帧尚未被 UI 线程消费，则跳过重复 PostMessage，避免积压。
                    if (Interlocked.Exchange(ref framePending, 1) == 0)
                    {
                        if (!PostMessageW(hwnd, WmAppMotionFrame, 0, 0))
                            Interlocked.Exchange(ref framePending, 0);
                    }
                }
            }
            catch
            {
                abnormalExit = true;
            }
            finally
            {
                // 由工作线程独占释放所有内核句柄，确保等待未结束前永不跨线程关闭在用句柄。
                lock (stateLock)
                {
                    if (abnormalExit) Volatile.Write(ref workerFailed, 1);
                    Volatile.Write(ref workerExited, 1);
                    CloseOwnedHandlesLocked();
                }
                // 异常退出且窗口未关闭时主动通知 UI 线程立即接管兜底定时器，避免进行中的动效悬空。
                if (abnormalExit && Volatile.Read(ref disposed) == 0 && hwnd != 0)
                    PostMessageW(hwnd, WmAppMotionFallback, 0, 0);
            }
        }

        private static WaitCompositorClockDelegate? ResolveCompositorClock()
        {
            nint mod = GetModuleHandleW("dcomp.dll");
            if (mod == 0) mod = LoadLibraryW("dcomp.dll");
            if (mod == 0) return null;
            nint proc = GetProcAddressAnsi(mod, "DCompositionWaitForCompositorClock");
            return proc != 0 ? Marshal.GetDelegateForFunctionPointer<WaitCompositorClockDelegate>(proc) : null;
        }

        private static void CloseKernelHandle(ref nint handle)
        {
            if (handle != 0)
            {
                CloseHandle(handle);
                handle = 0;
            }
        }

        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
        private static extern nint LoadLibraryW(string fileName);

        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Ansi, EntryPoint = "GetProcAddress")]
        private static extern nint GetProcAddressAnsi(nint module, string procName);

        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
        private static extern nint CreateEventW(nint attributes, bool manualReset, bool initialState, string? name);

        [DllImport("kernel32.dll", ExactSpelling = true)]
        private static extern bool SetEvent(nint handle);

        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
        private static extern nint CreateWaitableTimerExW(nint attributes, string? name, uint flags, uint desiredAccess);

        [DllImport("kernel32.dll", ExactSpelling = true)]
        private static extern bool SetWaitableTimer(nint timer, ref long dueTime, int period, nint completionRoutine, nint arg, bool resume);

        [DllImport("kernel32.dll", ExactSpelling = true)]
        private static extern uint WaitForMultipleObjects(uint count, nint[] handles, bool waitAll, uint milliseconds);

        [DllImport("kernel32.dll", ExactSpelling = true)]
        private static extern bool CloseHandle(nint handle);

        [DllImport("user32.dll", ExactSpelling = true)]
        private static extern bool PostMessageW(nint hwnd, uint msg, nint wParam, nint lParam);
    }
}
