#nullable enable
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    // DirectComposition GPU 原子合成舞台：
    // 工具台主体 HWND 保留原生 GDI 与子 EDIT 控件交互能力，在开合与切签高度变化期间，
    // 由独立的点击穿透 WS_EX_NOREDIRECTIONBITMAP 舞台窗口在 DWM 硬件 VSync 线程上单次 Commit 原子驱动。
    // 关键约束：
    // 1) AddVisual(child, insertAbove=0, ref=0) 才是插到最顶层（TRUE+NULL 会反序插到最底层）；
    // 2) DCOMPOSITION_BORDER_MODE_SOFT = 0（1 是 HARD）；
    // 3) 切签使用固定底边最大包络的舞台窗口，连切期间不移动舞台 HWND，彻底消除 22px 舞台跳位；
    // 4) 旧主体在下层保持 100% 不透明，新主体在上层 0→1 覆盖淡入，彻底消除 SourceOver 中途黑底塌陷。
    private sealed class ToolsCompositionStage : IDisposable
    {
        private const string StageClassName = "IMao.GameTools.Stage";

        // Windows SDK 10.0.26100.0 实测验证的 COM IID 与 x64 MSVC 虚表槽位（含同名重载倒序规则）
        private static readonly Guid IidDxgiDevice = new("54ec77fa-1377-44e6-8c32-88fd5f44c84c");
        private static readonly Guid IidDxgiSurface1 = new("4AE63092-6327-4c1b-80AE-BFE12EA32B86");
        private static readonly Guid IidDCompDevice = new("C37EA93A-E7AA-450D-B16F-9746CB0407F3");

        private const uint DxgiFormatB8G8R8A8Unorm = 87;
        private const uint DxgiAlphaModeIgnore = 3;
        private const uint D3D11CreateDeviceBgraSupport = 0x20;
        private const uint D3D11SdkVersion = 7;
        private const int DCompBorderModeSoft = 0; // 系统头文件定义：SOFT=0 软边抗锯齿，HARD=1 硬边
        private const int DCompInterpNearest = 0;

        private nint stageHwnd;
        private nint d3dDevice;
        private nint dxgiDevice;
        private nint dcompDevice;
        private nint target;
        private nint rootVisual;
        private nint rootClip;
        private nint rootEffect;
        private nint bgSurface;
        private nint borderSurface;
        private nint goldSurface;

        private readonly List<nint> transientCom = [];
        private int stageX, stageY, stageW, stageH;
        private bool unavailable;
        private bool disposed;

        public bool IsVisible { get; private set; }
        public nint Handle => stageHwnd;
        internal int HeightMorphStartCount { get; private set; }

        // 切签高度过渡参数包（全部为物理像素；EnvelopeY/EnvelopeH 为固定底边最大包络）
        internal readonly record struct HeightMorphParams(
            int X, int EnvelopeY, int Width, int EnvelopeH,
            int FromH, int TargetH, int CornerRadius,
            nint OldDc, int OldH, int OldHeadPx, int OldFootPx,
            nint NewDc, int NewH, int NewHeadPx, int NewFootPx,
            bool HasUnderline, float TabFromX, float TabFromW, float TabToX, float TabToW,
            float UnderlineOffsetY, float UnderlineH,
            int DurationMs);

        // 工具台开合参数包（全部为物理像素）
        internal readonly record struct OpenCloseParams(
            bool Expanding, int X, int Y, int Width, int Height,
            int CornerRadius, int SlidePx, nint PanelDc, int DurationMs);

        public bool EnsureReady()
        {
            if (disposed || unavailable) return false;
            if (dcompDevice != 0 && stageHwnd != 0)
            {
                if (CheckDeviceValid()) return true;
                ReleaseDCompObjects();
            }
            if (!EnsureStageWindow()) { unavailable = true; return false; }
            if (!InitializeDComp())
            {
                ReleaseDCompObjects();
                unavailable = true;
                return false;
            }
            return true;
        }

        public bool StartHeightMorph(in HeightMorphParams p)
        {
            if (!EnsureReady() || !EnsureSolidSurfaces() || p.Width <= 0 || p.EnvelopeH <= 0 || p.NewDc == 0 || p.DurationMs <= 0)
                return false;

            try
            {
                ClearTransientScene();

                float w = p.Width;
                float eh = p.EnvelopeH;
                int clampedFrom = Math.Clamp(p.FromH, 1, p.EnvelopeH);
                int clampedTarget = Math.Clamp(p.TargetH, 1, p.EnvelopeH);
                float startTop = eh - clampedFrom;
                float endTop = eh - clampedTarget;
                float dur = p.DurationMs / 1000f;
                float rad = Math.Clamp(p.CornerRadius, 0, Math.Min(p.Width, Math.Min(clampedFrom, clampedTarget)) / 2f);
                bool shrinking = clampedTarget < clampedFrom;

                // 1) 根节点复位：软边抗锯齿（SOFT=0）、满不透明度、动态高度裁切框
                CheckHr(VisualSetOffsetXFloat(rootVisual, 0f));
                CheckHr(VisualSetOffsetYFloat(rootVisual, 0f));
                CheckHr(VisualSetBorderMode(rootVisual, DCompBorderModeSoft));
                CheckHr(EffectSetOpacityFloat(rootEffect, 1f));
                CheckHr(VisualSetEffect(rootVisual, rootEffect));

                CheckHr(ClipSetLeftFloat(rootClip, 0f));
                CheckHr(ClipSetRightFloat(rootClip, w));
                CheckHr(ClipSetBottomFloat(rootClip, eh));
                CheckHr(ClipSetTopAnim(rootClip, CreateCubicOutAnim(startTop, endTop, dur)));
                SetUniformClipRadius(rootClip, rad);
                CheckHr(VisualSetClipObj(rootVisual, rootClip));

                // 2) 最底层：黑曜石纯色底板（4×4 纹理硬件拉伸）
                AddSolidVisual(bgSurface, 0f, 0f, w, eh);

                // 3) 旧页中区：保持 100% 不透明垫底，避免双层半透明 SourceOver 在中点漏出黑底
                int oldBodyH = p.OldDc != 0 ? Math.Max(0, p.OldH - p.OldHeadPx - p.OldFootPx) : 0;
                if (oldBodyH > 0)
                {
                    nint oldSurf = UploadSurface(p.OldDc, 0, p.OldHeadPx, p.Width, oldBodyH);
                    nint oldVis = CreateVisualTracked();
                    float oldY = shrinking ? (startTop + p.OldHeadPx) : (eh - p.OldFootPx - oldBodyH);
                    CheckHr(VisualSetContent(oldVis, oldSurf));
                    CheckHr(VisualSetOffsetXFloat(oldVis, 0f));
                    CheckHr(VisualSetOffsetYFloat(oldVis, oldY));
                    AppendChildOnTop(oldVis);
                }

                // 4) 新页中区：叠在旧页中区正上方做 0→1 平滑覆盖淡入（重叠区像素严格 old*(1-a)+new*a，零黑洞）
                int newBodyH = Math.Max(0, p.NewH - p.NewHeadPx - p.NewFootPx);
                if (newBodyH > 0)
                {
                    nint newSurf = UploadSurface(p.NewDc, 0, p.NewHeadPx, p.Width, newBodyH);
                    nint newVis = CreateVisualTracked();
                    nint newEff = CreateEffectGroupTracked();
                    float newY = eh - p.NewFootPx - newBodyH;
                    nint newOpAnim = shrinking
                        ? CreateSmoothstepAnim(0f, 1f, dur * 0.78f, dur * 0.08f)
                        : CreateSmoothstepAnim(0.10f, 1f, dur * 0.80f, 0f);
                    CheckHr(VisualSetContent(newVis, newSurf));
                    CheckHr(VisualSetOffsetXFloat(newVis, 0f));
                    CheckHr(VisualSetOffsetYFloat(newVis, newY));
                    CheckHr(EffectSetOpacityAnim(newEff, newOpAnim));
                    CheckHr(VisualSetEffect(newVis, newEff));
                    AppendChildOnTop(newVis);
                }

                // 5) 左右 1px 细银边（在顶栏/底栏下方，保持顶底四角抗锯齿微倒角不被覆写）
                AddSolidVisual(borderSurface, 0f, 0f, 1f, eh);
                AddSolidVisual(borderSurface, Math.Max(0f, w - 1f), 0f, 1f, eh);

                // 6) 顶栏图层（与 rootClip.Top 共用完全一致的 Cubic-Out 曲线，DWM 同帧同步求值）
                if (p.NewHeadPx > 0)
                {
                    nint headSurf = UploadSurface(p.NewDc, 0, 0, p.Width, p.NewHeadPx);
                    nint headVis = CreateVisualTracked();
                    CheckHr(VisualSetContent(headVis, headSurf));
                    CheckHr(VisualSetOffsetXFloat(headVis, 0f));
                    CheckHr(VisualSetOffsetYAnim(headVis, CreateCubicOutAnim(startTop, endTop, dur)));
                    AppendChildOnTop(headVis);
                }
                else
                {
                    nint topEdge = CreateVisualTracked();
                    nint topScale = CreateScaleTracked();
                    CheckHr(VisualSetContent(topEdge, borderSurface));
                    CheckHr(VisualSetBitmapInterpolationMode(topEdge, DCompInterpNearest));
                    CheckHr(ScaleSetXFloat(topScale, w / 4f));
                    CheckHr(ScaleSetYFloat(topScale, 0.25f));
                    CheckHr(VisualSetTransformObj(topEdge, topScale));
                    CheckHr(VisualSetOffsetXFloat(topEdge, 0f));
                    CheckHr(VisualSetOffsetYAnim(topEdge, CreateCubicOutAnim(startTop, endTop, dur)));
                    AppendChildOnTop(topEdge);
                }

                // 7) 独立香槟金页签下划线图层（位于顶栏正上方，水平横移与垂直跟随同步提交）
                if (p.HasUnderline && p.NewHeadPx > 0)
                {
                    nint ulVis = CreateVisualTracked();
                    nint ulScale = CreateScaleTracked();
                    CheckHr(VisualSetContent(ulVis, goldSurface));
                    CheckHr(VisualSetBitmapInterpolationMode(ulVis, DCompInterpNearest));
                    CheckHr(ScaleSetXAnim(ulScale, CreateCubicOutAnim(Math.Max(4f, p.TabFromW) / 4f, Math.Max(4f, p.TabToW) / 4f, dur)));
                    CheckHr(ScaleSetYFloat(ulScale, Math.Max(2f, p.UnderlineH) / 4f));
                    CheckHr(VisualSetTransformObj(ulVis, ulScale));
                    CheckHr(VisualSetOffsetXAnim(ulVis, CreateCubicOutAnim(p.TabFromX, p.TabToX, dur)));
                    CheckHr(VisualSetOffsetYAnim(ulVis, CreateCubicOutAnim(startTop + p.UnderlineOffsetY, endTop + p.UnderlineOffsetY, dur)));
                    AppendChildOnTop(ulVis);
                }

                // 8) 最顶层：锚定底栏图层（真实 footerHeight）
                if (p.NewFootPx > 0)
                {
                    nint footSurf = UploadSurface(p.NewDc, 0, p.NewH - p.NewFootPx, p.Width, p.NewFootPx);
                    nint footVis = CreateVisualTracked();
                    CheckHr(VisualSetContent(footVis, footSurf));
                    CheckHr(VisualSetOffsetXFloat(footVis, 0f));
                    CheckHr(VisualSetOffsetYFloat(footVis, eh - p.NewFootPx));
                    AppendChildOnTop(footVis);
                }
                else
                {
                    AddSolidVisual(borderSurface, 0f, Math.Max(0f, eh - 1f), w, 1f);
                }

                // 9) 固定底边最大包络：若舞台已按同一包络可见，绝不移动舞台 HWND，直接原子 Commit，根除连切 22px 跳位！
                bool needMoveOrShow = !IsVisible || stageX != p.X || stageY != p.EnvelopeY || stageW != p.Width || stageH != p.EnvelopeH;
                CheckHr(DeviceCommit(dcompDevice));
                if (needMoveOrShow)
                {
                    if (!SetWindowPos(stageHwnd, -1, p.X, p.EnvelopeY, p.Width, p.EnvelopeH, 0x0150)) // 不激活、显示窗口且不拷贝旧位图
                        throw new InvalidOperationException("stage SetWindowPos failed");
                    stageX = p.X; stageY = p.EnvelopeY; stageW = p.Width; stageH = p.EnvelopeH;
                }
                IsVisible = true;
                HeightMorphStartCount++;
                return true;
            }
            catch
            {
                ForceHideAndClear();
                return false;
            }
        }

        public bool StartOpenClose(in OpenCloseParams p)
        {
            if (!EnsureReady() || p.Width <= 0 || p.Height <= 0 || p.PanelDc == 0 || p.DurationMs <= 0)
                return false;

            try
            {
                ClearTransientScene();

                float w = p.Width;
                float h = p.Height;
                float dur = p.DurationMs / 1000f;
                float restRad = Math.Clamp(p.CornerRadius, 0, Math.Min(w, h) / 2f);
                float slide = Math.Max(0f, p.SlidePx);

                // 放宽起止胶囊至 76%×74%，兼顾轻柔舒展感与不劈裂两侧按钮文字。
                float pillW = Math.Clamp(w * 0.76f, Math.Min(w, 220f), w);
                float pillH = Math.Clamp(h * 0.74f, Math.Min(h, 64f), h);
                float pillLeft = (w - pillW) * 0.5f;
                float pillRight = pillLeft + pillW;
                float pillTop = h - pillH;
                float pillRad = Math.Clamp(Math.Max(restRad, 10f), 0f, Math.Min(pillW, pillH) * 0.5f);

                float l0 = p.Expanding ? pillLeft : 0f, l1 = p.Expanding ? 0f : pillLeft;
                float r0 = p.Expanding ? pillRight : w, r1 = p.Expanding ? w : pillRight;
                float t0 = p.Expanding ? pillTop : 0f, t1 = p.Expanding ? 0f : pillTop;
                float rad0 = p.Expanding ? pillRad : restRad, rad1 = p.Expanding ? restRad : pillRad;
                float y0 = p.Expanding ? slide : 0f, y1 = p.Expanding ? 0f : slide;

                nint panelSurf = UploadSurface(p.PanelDc, 0, 0, p.Width, p.Height);
                nint panelVis = CreateVisualTracked();
                CheckHr(VisualSetContent(panelVis, panelSurf));
                CheckHr(VisualSetOffsetXFloat(panelVis, 0f));
                CheckHr(VisualSetOffsetYFloat(panelVis, 0f));
                AppendChildOnTop(panelVis);

                CheckHr(VisualSetBorderMode(rootVisual, DCompBorderModeSoft));
                CheckHr(VisualSetOffsetXFloat(rootVisual, 0f));
                CheckHr(VisualSetOffsetYAnim(rootVisual, CreateCubicOutAnim(y0, y1, dur)));

                nint opAnim = p.Expanding
                    ? CreateSmoothstepAnim(0f, 1f, dur * 0.76f)
                    : CreateSmoothstepAnim(1f, 0f, dur * 0.96f);
                CheckHr(EffectSetOpacityAnim(rootEffect, opAnim));
                CheckHr(VisualSetEffect(rootVisual, rootEffect));

                CheckHr(ClipSetLeftAnim(rootClip, CreateCubicOutAnim(l0, l1, dur)));
                CheckHr(ClipSetRightAnim(rootClip, CreateCubicOutAnim(r0, r1, dur)));
                CheckHr(ClipSetTopAnim(rootClip, CreateCubicOutAnim(t0, t1, dur)));
                CheckHr(ClipSetBottomFloat(rootClip, h));
                SetAnimatedClipRadius(rootClip, rad0, rad1, dur);
                CheckHr(VisualSetClipObj(rootVisual, rootClip));

                int targetStageH = p.Height + Math.Max(0, p.SlidePx);
                CheckHr(DeviceCommit(dcompDevice));
                if (!SetWindowPos(stageHwnd, -1, p.X, p.Y, p.Width, targetStageH, 0x0150)) // 不激活、显示窗口且不拷贝旧位图
                    throw new InvalidOperationException("stage open/close SetWindowPos failed");
                stageX = p.X; stageY = p.Y; stageW = p.Width; stageH = targetStageH;
                IsVisible = true;
                return true;
            }
            catch
            {
                ForceHideAndClear();
                return false;
            }
        }

        public void Hide()
        {
            ForceHideAndClear();
        }

        private void ForceHideAndClear()
        {
            // 无条件按真实 HWND 隐藏，避免 Commit 失败前已 ShowWindow 却因 IsVisible=false 漏隐藏。
            if (stageHwnd != 0) ShowWindow(stageHwnd, 0);
            IsVisible = false;
            stageW = stageH = 0;
            ClearTransientScene();
            if (dcompDevice != 0) DeviceCommit(dcompDevice);
        }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            if (stageHwnd != 0) ShowWindow(stageHwnd, 0);
            IsVisible = false;
            stageW = stageH = 0;
            ReleaseDCompObjects();
            if (stageHwnd != 0)
            {
                DestroyWindow(stageHwnd);
                stageHwnd = 0;
            }
        }

        // 将子视觉对象按从底到顶的绘制顺序追加到最顶层（referenceVisual == 0 时 insertAbove 必须传 0）。
        private void AppendChildOnTop(nint child) => CheckHr(VisualAddChild(rootVisual, child, 0, 0));

        private bool EnsureStageWindow()
        {
            if (stageHwnd != 0) return true;
            nint instance = GetModuleHandleW(null);
            var cls = new Class
            {
                Instance = instance,
                Cursor = LoadCursorW(0, 32512),
                Name = StageClassName,
                Proc = GetDefWindowProcPointer()
            };
            if (RegisterClassW(ref cls) == 0 && Marshal.GetLastWin32Error() != 1410)
                return false;
            // WS_EX_TOPMOST(0x8) | WS_EX_TRANSPARENT(0x20) | WS_EX_TOOLWINDOW(0x80) |
            // WS_EX_LAYERED(0x80000) | WS_EX_NOREDIRECTIONBITMAP(0x200000) | WS_EX_NOACTIVATE(0x8000000)
            const uint exStyle = 0x082800A8u;
            stageHwnd = CreateWindowExW(exStyle, StageClassName, "", 0x80000000u, 0, 0, 1, 1, 0, 0, instance, 0);
            if (stageHwnd == 0) return false;
            int noRound = 1;
            DwmSetWindowAttribute(stageHwnd, 33, ref noRound, 4);
            int noBorder = unchecked((int)0xFFFFFFFE);
            DwmSetWindowAttribute(stageHwnd, 34, ref noBorder, 4);
            return true;
        }

        private static nint GetDefWindowProcPointer()
        {
            nint user32 = GetModuleHandleW("user32.dll");
            return user32 != 0 ? GetProcAddress(user32, "DefWindowProcW") : 0;
        }

        private bool InitializeDComp()
        {
            uint[] levels = [0xb100, 0xb000, 0xa100, 0xa000, 0x9300, 0x9100];
            nint immediateCtx = 0;
            // 舞台仅需 DXGI 表面承载一次 GDI BitBlt，实际 60fps 合成与动画均由 dwm.exe 硬件执行；
            // 优先使用轻量 WARP（单线程+BGRA，初始化仅 ~2~4ms、+0.5MB，零显卡驱动争抢），失败再回退硬件设备。
            const uint createFlags = D3D11CreateDeviceBgraSupport | 0x1u; // 启用 BGRA 支持与单线程模式
            int hr = D3D11CreateDevice(0, 5 /*轻量WARP*/, 0, createFlags, levels, (uint)levels.Length,
                D3D11SdkVersion, out d3dDevice, out _, out immediateCtx);
            if (hr < 0)
            {
                hr = D3D11CreateDevice(0, 1 /*硬件回退*/, 0, createFlags, levels, (uint)levels.Length,
                    D3D11SdkVersion, out d3dDevice, out _, out immediateCtx);
            }
            if (immediateCtx != 0) Marshal.Release(immediateCtx);
            if (hr < 0 || d3dDevice == 0) return false;

            Guid dxgiIid = IidDxgiDevice;
            if (Marshal.QueryInterface(d3dDevice, ref dxgiIid, out dxgiDevice) < 0 || dxgiDevice == 0)
                return false;

            Guid dcompIid = IidDCompDevice;
            if (DCompositionCreateDevice(dxgiDevice, ref dcompIid, out dcompDevice) < 0 || dcompDevice == 0)
                return false;

            if (DeviceCreateTargetForHwnd(dcompDevice, stageHwnd, 1, out target) < 0 || target == 0) return false;
            if (DeviceCreateVisual(dcompDevice, out rootVisual) < 0 || rootVisual == 0) return false;
            if (DeviceCreateRectangleClip(dcompDevice, out rootClip) < 0 || rootClip == 0) return false;
            if (DeviceCreateEffectGroup(dcompDevice, out rootEffect) < 0 || rootEffect == 0) return false;
            if (TargetSetRoot(target, rootVisual) < 0) return false;
            return true;
        }

        // 3 张 4×4 纯色贴图仅在切签高度过渡时懒加载，开合动效跳过无谓的 3 次 DXGI/GDI 表面初始化。
        private bool EnsureSolidSurfaces()
        {
            if (bgSurface == 0) bgSurface = CreateSolidSurface(BgMain);
            if (borderSurface == 0) borderSurface = CreateSolidSurface(BorderOuter);
            if (goldSurface == 0) goldSurface = CreateSolidSurface(Gold);
            return bgSurface != 0 && borderSurface != 0 && goldSurface != 0;
        }

        private bool CheckDeviceValid()
        {
            if (dcompDevice == 0) return false;
            return DeviceCheckDeviceState(dcompDevice, out int valid) >= 0 && valid != 0;
        }

        private void ClearTransientScene()
        {
            if (rootVisual != 0)
            {
                VisualRemoveAllVisuals(rootVisual);
                VisualSetClipObj(rootVisual, 0);
                VisualSetEffect(rootVisual, 0);
            }
            for (int i = transientCom.Count - 1; i >= 0; i--)
            {
                if (transientCom[i] != 0) Marshal.Release(transientCom[i]);
            }
            transientCom.Clear();
        }

        private void ReleaseDCompObjects()
        {
            ClearTransientScene();
            if (target != 0) TargetSetRoot(target, 0);
            ReleaseCom(ref goldSurface);
            ReleaseCom(ref borderSurface);
            ReleaseCom(ref bgSurface);
            ReleaseCom(ref rootEffect);
            ReleaseCom(ref rootClip);
            ReleaseCom(ref rootVisual);
            ReleaseCom(ref target);
            ReleaseCom(ref dcompDevice);
            ReleaseCom(ref dxgiDevice);
            ReleaseCom(ref d3dDevice);
        }

        private static void ReleaseCom(ref nint ptr)
        {
            if (ptr != 0)
            {
                Marshal.Release(ptr);
                ptr = 0;
            }
        }

        private nint Track(nint comPtr)
        {
            if (comPtr != 0) transientCom.Add(comPtr);
            return comPtr;
        }

        private nint CreateVisualTracked()
        {
            CheckHr(DeviceCreateVisual(dcompDevice, out nint vis));
            return Track(vis);
        }

        private nint CreateEffectGroupTracked()
        {
            CheckHr(DeviceCreateEffectGroup(dcompDevice, out nint eff));
            return Track(eff);
        }

        private nint CreateScaleTracked()
        {
            CheckHr(DeviceCreateScaleTransform(dcompDevice, out nint scale));
            return Track(scale);
        }

        private void AddSolidVisual(nint solidSurface, float x, float y, float w, float h)
        {
            if (w <= 0f || h <= 0f) return;
            nint vis = CreateVisualTracked();
            nint sc = CreateScaleTracked();
            CheckHr(VisualSetContent(vis, solidSurface));
            CheckHr(VisualSetBitmapInterpolationMode(vis, DCompInterpNearest)); // 纯色与 1px 细边用最近邻杜绝模糊
            CheckHr(ScaleSetXFloat(sc, w / 4f));
            CheckHr(ScaleSetYFloat(sc, h / 4f));
            CheckHr(VisualSetTransformObj(vis, sc));
            CheckHr(VisualSetOffsetXFloat(vis, x));
            CheckHr(VisualSetOffsetYFloat(vis, y));
            AppendChildOnTop(vis);
        }

        private nint CreateSolidSurface(uint rgb)
        {
            if (DeviceCreateSurface(dcompDevice, 4, 4, DxgiFormatB8G8R8A8Unorm, DxgiAlphaModeIgnore, out nint surf) < 0 || surf == 0)
                return 0;
            Guid iid = IidDxgiSurface1;
            nint dxgiSurf = 0;
            bool begun = false;
            try
            {
                if (SurfaceBeginDraw(surf, 0, ref iid, out dxgiSurf, out var offset) < 0 || dxgiSurf == 0)
                    throw new InvalidOperationException();
                begun = true;
                if (DxgiSurfaceGetDC(dxgiSurf, 1, out nint hdc) < 0 || hdc == 0)
                    throw new InvalidOperationException();
                bool painted;
                try
                {
                    var oldBrush = SelectObject(hdc, GetStockObject(18));
                    var oldPen = SelectObject(hdc, GetStockObject(8));
                    SetDCBrushColor(hdc, Color(rgb));
                    painted = Rectangle(hdc, offset.X, offset.Y, offset.X + 5, offset.Y + 5);
                    SelectObject(hdc, oldPen);
                    SelectObject(hdc, oldBrush);
                }
                finally { CheckHr(DxgiSurfaceReleaseDC(dxgiSurf, 0)); }
                Marshal.Release(dxgiSurf);
                dxgiSurf = 0;
                begun = false;
                CheckHr(SurfaceEndDraw(surf));
                if (!painted) throw new InvalidOperationException();
                return surf;
            }
            catch
            {
                if (dxgiSurf != 0) Marshal.Release(dxgiSurf);
                if (begun) SurfaceEndDraw(surf);
                Marshal.Release(surf);
                return 0;
            }
        }

        // 将离屏 GDI 位图区块提交至 DXGI_ALPHA_MODE_IGNORE 表面，校验 BitBlt 成功且绝不重复调用 EndDraw。
        private nint UploadSurface(nint srcDc, int sx, int sy, int w, int h)
        {
            CheckHr(DeviceCreateSurface(dcompDevice, (uint)w, (uint)h, DxgiFormatB8G8R8A8Unorm, DxgiAlphaModeIgnore, out nint surf));
            Track(surf);
            Guid iid = IidDxgiSurface1;
            nint dxgiSurf = 0;
            bool begun = false;
            try
            {
                CheckHr(SurfaceBeginDraw(surf, 0, ref iid, out dxgiSurf, out var offset));
                begun = true;
                CheckHr(DxgiSurfaceGetDC(dxgiSurf, 1, out nint hdc));
                bool copied;
                try
                {
                    copied = BitBlt(hdc, offset.X, offset.Y, w, h, srcDc, sx, sy, 0x00CC0020u);
                }
                finally { CheckHr(DxgiSurfaceReleaseDC(dxgiSurf, 0)); }
                Marshal.Release(dxgiSurf);
                dxgiSurf = 0;
                begun = false;
                CheckHr(SurfaceEndDraw(surf));
                if (!copied) throw new InvalidOperationException("UploadSurface BitBlt failed");
                return surf;
            }
            catch
            {
                if (dxgiSurf != 0) Marshal.Release(dxgiSurf);
                if (begun) SurfaceEndDraw(surf);
                throw;
            }
        }

        // Cubic-Out 硬件多项式：f(t) = a + (b-a)*(3u - 3u^2 + u^3), u = t/d
        private nint CreateCubicOutAnim(float from, float to, float durationSec, float delaySec = 0f)
        {
            CheckHr(DeviceCreateAnimation(dcompDevice, out nint anim));
            Track(anim);
            float d = Math.Max(0.001f, durationSec);
            float delta = to - from;
            float invD = 1f / d;
            if (delaySec > 0.0001f)
                CheckHr(AnimAddCubic(anim, 0.0, from, 0f, 0f, 0f));
            CheckHr(AnimAddCubic(anim, delaySec, from, 3f * delta * invD, -3f * delta * invD * invD, delta * invD * invD * invD));
            CheckHr(AnimEnd(anim, delaySec + d, to));
            return anim;
        }

        // Smoothstep 硬件多项式：f(t) = a + (b-a)*(3u^2 - 2u^3), u = t/d
        private nint CreateSmoothstepAnim(float from, float to, float durationSec, float delaySec = 0f)
        {
            CheckHr(DeviceCreateAnimation(dcompDevice, out nint anim));
            Track(anim);
            float d = Math.Max(0.001f, durationSec);
            float delta = to - from;
            float invD = 1f / d;
            if (delaySec > 0.0001f)
                CheckHr(AnimAddCubic(anim, 0.0, from, 0f, 0f, 0f));
            CheckHr(AnimAddCubic(anim, delaySec, from, 0f, 3f * delta * invD * invD, -2f * delta * invD * invD * invD));
            CheckHr(AnimEnd(anim, delaySec + d, to));
            return anim;
        }

        private static void SetUniformClipRadius(nint clip, float rad)
        {
            CheckHr(CallFloatSlot(clip, 12, rad)); // TopLeftRadiusX
            CheckHr(CallFloatSlot(clip, 14, rad)); // TopLeftRadiusY
            CheckHr(CallFloatSlot(clip, 16, rad)); // TopRightRadiusX
            CheckHr(CallFloatSlot(clip, 18, rad)); // TopRightRadiusY
            CheckHr(CallFloatSlot(clip, 20, rad)); // BottomLeftRadiusX
            CheckHr(CallFloatSlot(clip, 22, rad)); // BottomLeftRadiusY
            CheckHr(CallFloatSlot(clip, 24, rad)); // BottomRightRadiusX
            CheckHr(CallFloatSlot(clip, 26, rad)); // BottomRightRadiusY
        }

        private void SetAnimatedClipRadius(nint clip, float fromRad, float toRad, float dur)
        {
            nint anim = CreateCubicOutAnim(fromRad, toRad, dur);
            CheckHr(CallPtrSlot(clip, 11, anim)); // TopLeftRadiusX
            CheckHr(CallPtrSlot(clip, 13, anim)); // TopLeftRadiusY
            CheckHr(CallPtrSlot(clip, 15, anim)); // TopRightRadiusX
            CheckHr(CallPtrSlot(clip, 17, anim)); // TopRightRadiusY
            CheckHr(CallPtrSlot(clip, 19, anim)); // BottomLeftRadiusX
            CheckHr(CallPtrSlot(clip, 21, anim)); // BottomLeftRadiusY
            CheckHr(CallPtrSlot(clip, 23, anim)); // BottomRightRadiusX
            CheckHr(CallPtrSlot(clip, 25, anim)); // BottomRightRadiusY
        }

        private static void CheckHr(int hr)
        {
            if (hr < 0) Marshal.ThrowExceptionForHR(hr);
        }

        private static TSlot GetSlot<TSlot>(nint comPtr, int index) where TSlot : Delegate
        {
            nint vtable = Marshal.ReadIntPtr(comPtr);
            nint fn = Marshal.ReadIntPtr(vtable, index * IntPtr.Size);
            return Marshal.GetDelegateForFunctionPointer<TSlot>(fn);
        }

        // 通用安全 COM 虚表委托定义（零 unsafe）
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int Hr0(nint self);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrIntOut(nint self, out int value);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrPtrOut(nint self, out nint value);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrPtr(nint self, nint arg);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrFloat(nint self, float arg);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrInt(nint self, int arg);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrCreateTarget(nint self, nint hwnd, int topmost, out nint target);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrCreateSurface(nint self, uint w, uint h, uint format, uint alpha, out nint surface);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrAddVisual(nint self, nint child, int insertAbove, nint reference);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrBeginDraw(nint self, nint rect, ref Guid iid, out nint updateObj, out Point offset);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrGetDC(nint self, int discard, out nint hdc);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrAddCubic(nint self, double beginOffset, float c0, float c1, float c2, float c3);
        [UnmanagedFunctionPointer(CallingConvention.StdCall)] private delegate int HrAnimEnd(nint self, double endOffset, float endValue);

        private static int CallFloatSlot(nint obj, int slot, float value) => GetSlot<HrFloat>(obj, slot)(obj, value);
        private static int CallPtrSlot(nint obj, int slot, nint value) => GetSlot<HrPtr>(obj, slot)(obj, value);

        // IDCompositionDevice
        private static int DeviceCommit(nint d) => GetSlot<Hr0>(d, 3)(d);
        private static int DeviceCreateTargetForHwnd(nint d, nint h, int top, out nint t) => GetSlot<HrCreateTarget>(d, 6)(d, h, top, out t);
        private static int DeviceCreateVisual(nint d, out nint v) => GetSlot<HrPtrOut>(d, 7)(d, out v);
        private static int DeviceCreateSurface(nint d, uint w, uint h, uint fmt, uint a, out nint s) => GetSlot<HrCreateSurface>(d, 8)(d, w, h, fmt, a, out s);
        private static int DeviceCreateScaleTransform(nint d, out nint s) => GetSlot<HrPtrOut>(d, 13)(d, out s);
        private static int DeviceCreateEffectGroup(nint d, out nint e) => GetSlot<HrPtrOut>(d, 23)(d, out e);
        private static int DeviceCreateRectangleClip(nint d, out nint c) => GetSlot<HrPtrOut>(d, 24)(d, out c);
        private static int DeviceCreateAnimation(nint d, out nint a) => GetSlot<HrPtrOut>(d, 25)(d, out a);
        private static int DeviceCheckDeviceState(nint d, out int valid) => GetSlot<HrIntOut>(d, 26)(d, out valid);

        // IDCompositionTarget
        private static int TargetSetRoot(nint t, nint v) => GetSlot<HrPtr>(t, 3)(t, v);

        // IDCompositionVisual（实测 MSVC 重载顺序：Anim 槽在先，Float 槽在后）
        private static int VisualSetOffsetXAnim(nint v, nint a) => GetSlot<HrPtr>(v, 3)(v, a);
        private static int VisualSetOffsetXFloat(nint v, float x) => GetSlot<HrFloat>(v, 4)(v, x);
        private static int VisualSetOffsetYAnim(nint v, nint a) => GetSlot<HrPtr>(v, 5)(v, a);
        private static int VisualSetOffsetYFloat(nint v, float y) => GetSlot<HrFloat>(v, 6)(v, y);
        private static int VisualSetTransformObj(nint v, nint t) => GetSlot<HrPtr>(v, 7)(v, t);
        private static int VisualSetEffect(nint v, nint e) => GetSlot<HrPtr>(v, 10)(v, e);
        private static int VisualSetBitmapInterpolationMode(nint v, int m) => GetSlot<HrInt>(v, 11)(v, m);
        private static int VisualSetBorderMode(nint v, int m) => GetSlot<HrInt>(v, 12)(v, m);
        private static int VisualSetClipObj(nint v, nint c) => GetSlot<HrPtr>(v, 13)(v, c);
        private static int VisualSetContent(nint v, nint s) => GetSlot<HrPtr>(v, 15)(v, s);
        private static int VisualAddChild(nint v, nint child, int above, nint refVis) => GetSlot<HrAddVisual>(v, 16)(v, child, above, refVis);
        private static int VisualRemoveAllVisuals(nint v) => GetSlot<Hr0>(v, 18)(v);

        // IDCompositionScaleTransform
        private static int ScaleSetXAnim(nint s, nint a) => GetSlot<HrPtr>(s, 3)(s, a);
        private static int ScaleSetXFloat(nint s, float x) => GetSlot<HrFloat>(s, 4)(s, x);
        private static int ScaleSetYFloat(nint s, float y) => GetSlot<HrFloat>(s, 6)(s, y);

        // IDCompositionEffectGroup
        private static int EffectSetOpacityAnim(nint e, nint a) => GetSlot<HrPtr>(e, 3)(e, a);
        private static int EffectSetOpacityFloat(nint e, float o) => GetSlot<HrFloat>(e, 4)(e, o);

        // IDCompositionRectangleClip
        private static int ClipSetLeftAnim(nint c, nint a) => GetSlot<HrPtr>(c, 3)(c, a);
        private static int ClipSetLeftFloat(nint c, float v) => GetSlot<HrFloat>(c, 4)(c, v);
        private static int ClipSetTopAnim(nint c, nint a) => GetSlot<HrPtr>(c, 5)(c, a);
        private static int ClipSetTopFloat(nint c, float v) => GetSlot<HrFloat>(c, 6)(c, v);
        private static int ClipSetRightAnim(nint c, nint a) => GetSlot<HrPtr>(c, 7)(c, a);
        private static int ClipSetRightFloat(nint c, float v) => GetSlot<HrFloat>(c, 8)(c, v);
        private static int ClipSetBottomFloat(nint c, float v) => GetSlot<HrFloat>(c, 10)(c, v);

        // IDCompositionSurface & IDXGISurface1
        private static int SurfaceBeginDraw(nint s, nint rect, ref Guid iid, out nint obj, out Point off) => GetSlot<HrBeginDraw>(s, 3)(s, rect, ref iid, out obj, out off);
        private static int SurfaceEndDraw(nint s) => GetSlot<Hr0>(s, 4)(s);
        private static int DxgiSurfaceGetDC(nint s, int discard, out nint hdc) => GetSlot<HrGetDC>(s, 11)(s, discard, out hdc);
        private static int DxgiSurfaceReleaseDC(nint s, nint dirty) => GetSlot<HrPtr>(s, 12)(s, dirty);

        // IDCompositionAnimation
        private static int AnimAddCubic(nint a, double begin, float c0, float c1, float c2, float c3) => GetSlot<HrAddCubic>(a, 5)(a, begin, c0, c1, c2, c3);
        private static int AnimEnd(nint a, double end, float val) => GetSlot<HrAnimEnd>(a, 8)(a, end, val);

        [DllImport("d3d11.dll", ExactSpelling = true)]
        private static extern int D3D11CreateDevice(
            nint adapter, int driverType, nint software, uint flags,
            [In] uint[] featureLevels, uint featureLevelCount, uint sdkVersion,
            out nint device, out uint featureLevel, out nint immediateContext);

        [DllImport("dcomp.dll", ExactSpelling = true)]
        private static extern int DCompositionCreateDevice(nint dxgiDevice, ref Guid iid, out nint dcompositionDevice);

        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Ansi)]
        private static extern nint GetProcAddress(nint module, string procName);
    }
}
