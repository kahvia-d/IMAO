using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;

namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    // 逻辑坐标系（滚动前）。方向导航、命中测试与自绘共用同一份槽位表，确保点击与聚焦严格一致。
    private readonly record struct Slot(int X, int Y, int W, int H, bool Pinned = false)
    {
        public int End => X + W;
        public int Bottom => Y + H;
    }

    private readonly record struct HeaderTab(string PageKey, string Label, Slot Area, bool Active);
    private readonly record struct Caption(Slot Area, string Text, int Size, bool Accent = false, string? Icon = null, bool Muted = false);

    private Slot[] slots = [];
    private readonly List<HeaderTab> headerTabs = [];
    private readonly List<Caption> captions = [];
    private Slot editor, back, close, leftShoulder, rightShoulder;
    private Slot leftSubTrigger, rightSubTrigger, routeManageExit;
    private bool collectionsOverflow, singleCollectionOverflow;
    private string collectionCounterText = "", manageTargetCaption = "";
    private int clipTop, limit, scroll, maxScroll;
    private int headerHeight = 44, footerHeight = 42;
    private int bodyDividerX = -1;
    private bool layoutDirty = true;
    private int LogicalWidth => (int)Math.Round(width / scale);
    private int LogicalHeight => (int)Math.Round(height / scale);

    private static int Units(string text, int size) =>
        (int)Math.Ceiling(text.Sum(c => c <= 127 ? 0.57 : 1.0) * size);

    // 半粗体按钮字宽估算（对齐 Microsoft YaHei UI SemiBold 实际渲染宽度，供手柄内嵌键帽对称预留使用）。
    private static int UnitsBold(string text, int size) =>
        (int)Math.Ceiling(text.Sum(c => c <= 127 ? 0.60 : 1.06) * size);

    private Slot Visible(Slot s) => s.Pinned ? s : s with { Y = s.Y - scroll };

    private int IndexOf(string key) => entries.FindIndex(e => e.Key == key);

    private void Arrange()
    {
        layoutDirty = false;
        cacheDirty = true;
        scrollFastPathValid = false;
        hover = -1;
        slots = new Slot[entries.Count];
        headerTabs.Clear();
        captions.Clear();
        editor = back = close = leftShoulder = rightShoulder = default;
        leftSubTrigger = rightSubTrigger = routeManageExit = default;
        collectionsOverflow = singleCollectionOverflow = false;
        collectionCounterText = manageTargetCaption = "";
        bodyDividerX = -1;

        int w = LogicalWidth, h = LogicalHeight;
        int margin = 16;
        int right = w - margin;
        int available = Math.Max(1, right - margin);

        // 1. 地图选点超薄微条（52px）
        if (CanvasTool != "pan" && prompt == null && !returnFailed)
        {
            headerHeight = 0;
            footerHeight = 0;
            clipTop = 0;
            limit = h;
            int backIdx = IndexOf("back");
            if (backIdx >= 0)
            {
                int bw = usingPad ? 122 : 98;
                slots[backIdx] = new(right - bw, (h - 32) / 2, bw, 32, true);
            }
            maxScroll = 0;
            SetScrollImmediate(0);
            return;
        }

        headerHeight = 44;
        close = new(w - 38, 7, 30, 30, true);

        // 2. 确认/刷怪/返回失败统一模态弹窗（520×208，支持窄屏自适应与手柄内嵌 A 键帽固定占位）
        if (prompt != null || returnFailed)
        {
            footerHeight = 58;
            clipTop = headerHeight + 1;
            int btnH = 38;
            int gap = 8;
            // 手柄态与两按钮确认窗统一在按钮两侧对称预留 18px 内嵌 A 键帽 + 8px 呼吸间隙（共 72px）：
            // 既保证焦点切换文字零横移不贴字，也让手柄↔键鼠互切时确认窗按钮零跳位、不从光标下跑掉；三按钮长英文弹窗键鼠态紧凑收拢为单行。
            int keycapReserve = usingPad || entries.Count <= 2 ? 72 : 34;
            int minBtnW = usingPad || entries.Count <= 2 ? 124 : 88;
            int[] widths = new int[entries.Count];
            int totalW = 0;
            for (int i = 0; i < entries.Count; i++)
            {
                // 放宽单按钮上限至 268px，确保英文 "Draw without farming" 等长按钮亦完整对称预留键帽与呼吸间隙。
                int wBtn = Math.Clamp(UnitsBold(entries[i].Label, 15) + keycapReserve, minBtnW, Math.Min(268, available));
                widths[i] = wBtn;
                totalW += wBtn;
            }
            if (entries.Count > 1) totalW += gap * (entries.Count - 1);

            if (totalW <= available)
            {
                limit = h - footerHeight;
                int btnY = limit + 10;
                int rx = right;
                for (int i = entries.Count - 1; i >= 0; i--)
                {
                    rx -= widths[i];
                    slots[i] = new(rx, btnY, widths[i], btnH, true);
                    rx -= gap;
                }
            }
            else
            {
                // 极窄屏或长英文标签自动两行整齐排布，绝不溢出边界。
                footerHeight = 98;
                limit = h - footerHeight;
                int row1Y = limit + 8;
                int row2Y = limit + 52;
                int fx = margin;
                int curY = row1Y;
                for (int i = 0; i < entries.Count; i++)
                {
                    int bw = Math.Min(widths[i], available);
                    if (fx > margin && fx + bw > right)
                    {
                        fx = margin;
                        curY = row2Y;
                    }
                    slots[i] = new(fx, curY, Math.Min(bw, right - fx), 36, true);
                    fx += bw + gap;
                }
            }

            int bodyY = clipTop + 16;
            if (subtitle.Length > 0)
            {
                var lines = subtitle.Split('\n');
                for (int li = 0; li < lines.Length; li++)
                {
                    int sz = li == 0 ? 15 : 14;
                    int wrapCount = Math.Max(1, (Units(lines[li], sz) + available - 1) / available);
                    int lh = wrapCount * (sz + 6);
                    captions.Add(new(new(margin, bodyY, available, lh), lines[li], sz, false, null, li > 0));
                    bodyY += lh + 6;
                }
            }
            maxScroll = Math.Max(0, bodyY - limit);
            ClampScrollToRange();
            return;
        }

        // 3. 顶栏导航标尺（4 签直达，手绘与声骸二级页显示返回箭头；统一 L1 16px 字号）
        bool isSubPage = Page == "hand" || EditingEnemy || groupPage.Length > 0;
        if (isSubPage)
        {
            back = new(10, 7, 30, 30, true);
        }
        else
        {
            int tx = 14;
            if (usingPad)
            {
                leftShoulder = new(tx, 12, 28, 20, true);
                tx += 36;
            }
            var tabs = GameToolPages.VisibleTabs(state);
            int rightLimit = close.X - 6 - (usingPad ? 32 : 0);
            int availTabsW = Math.Max(80, rightLimit - tx);
            int[] rawWidths = new int[tabs.Length];
            int totalRaw = 0;
            for (int ti = 0; ti < tabs.Length; ti++)
            {
                string tab = tabs[ti];
                string label = GameToolPages.Title(tab);
                // 当前导航页签仅保留固定菱形状态点，不再拼入变宽进度数字（进度统一由右对齐顶栏遥测区承载），
                // 确保切换路线或进度进位时 4 个顶栏页签像素级锁死、零横向位移。
                int extra = tab == "nav" ? 16 : 0;
                // 匹配 L1 16px 粗体激活态页签字宽，确保中英文均不触发省略号。
                rawWidths[ti] = Units(label, 16) + 30 + extra;
                totalRaw += rawWidths[ti] + (ti > 0 ? 6 : 0);
            }
            bool compactTabs = totalRaw > availTabsW;
            int tabGap = compactTabs ? 2 : 6;
            double shrink = compactTabs ? (double)Math.Max(60, availTabsW - tabGap * Math.Max(0, tabs.Length - 1)) / Math.Max(1, totalRaw - 6 * Math.Max(0, tabs.Length - 1)) : 1.0;
            for (int ti = 0; ti < tabs.Length; ti++)
            {
                string tab = tabs[ti];
                string label = GameToolPages.Title(tab);
                int tw = compactTabs ? Math.Max(46, (int)Math.Floor(rawWidths[ti] * shrink)) : rawWidths[ti];
                if (ti == tabs.Length - 1 && tx + tw > rightLimit) tw = Math.Max(40, rightLimit - tx);
                headerTabs.Add(new(tab, label, new(tx, 0, tw, headerHeight, true), tab == Page));
                tx += tw + tabGap;
            }
            if (usingPad)
                rightShoulder = new(Math.Min(close.X - 32, tx + 2), 12, 28, 20, true);
        }

        // 4. 分页主体布局
        if (Page == "route")
        {
            ArrangeRoute(w, h, margin, right, available);
        }
        else if (Page == "nav")
        {
            ArrangeNav(w, h, margin, right, available);
        }
        else if (Page == "hand")
        {
            ArrangeHand(w, h, margin, right, available);
        }
        else if (Page == "routes")
        {
            ArrangeRoutes(w, h, margin, right, available);
        }
        else if (Filtering)
        {
            int contentBottom = EditingEnemy ? ArrangeEnemy(w, h, margin, right, available)
                : ArrangeFilter(w, h, margin, right, available);
            maxScroll = Math.Max(0, contentBottom - limit);
            ClampScrollToRange();
            return;
        }
        ClampScrollToRange();
    }

    private bool PlaceHeaderAutoReplan(int right)
    {
        int idx = IndexOf("autoReplan");
        if (idx < 0) return false;
        int rw = Units(entries[idx].Label, 14) + 34;
        int tabsRight = rightShoulder.W > 0 ? rightShoulder.End + 10
            : headerTabs.Count > 0 ? headerTabs[^1].Area.End + 10 : 16;
        int ax = right - 34 - rw;
        if (ax >= tabsRight)
        {
            slots[idx] = new(ax, 8, rw, 28, true);
            return true;
        }
        return false;
    }

    private void ArrangeRoute(int w, int h, int margin, int right, int available)
    {
        footerHeight = 42;
        clipTop = headerHeight + 1;
        limit = h - footerHeight;
        bool autoInHeader = PlaceHeaderAutoReplan(right);

        bool wide = w >= 820;
        if (wide)
        {
            // 单排 6 工具轨 + 右侧固定执行双钮（1020×196 零翻页、零中转）
            int ctaW = Math.Min(200, Math.Max(168, available / 5));
            int railRight = right - ctaW - 22;
            bodyDividerX = railRight + 11;
            int railW = railRight - margin;
            int gap = 6;
            int toolCount = 6;
            // 给「加入当前视野」预留稍宽比例，适配 L2 15px 字号不截断
            double unit = (railW - gap * (toolCount - 1)) / (toolCount + 0.20);
            int tx = margin;
            int toolY = clipTop + 12;
            int toolH = Math.Max(68, limit - clipTop - 24);
            int col = 0;
            for (int i = 0; i < entries.Count; i++)
            {
                if (!entries[i].MapTool) continue;
                int tw = col == toolCount - 1 ? railRight - tx : (int)Math.Floor(unit);
                slots[i] = new(tx, toolY, tw, toolH, true);
                tx += tw + gap;
                col++;
            }

            // 右侧双层 CTA：上方 44px 主推进 + 下方 32px 次推进
            int ctaX = right - ctaW;
            int topH = Math.Min(44, (toolH - 6) * 58 / 100);
            int botH = toolH - topH - 6;
            int firstCta = -1, secondCta = -1;
            for (int i = 0; i < entries.Count; i++)
            {
                if (!entries[i].PreviewAction) continue;
                if (firstCta < 0) firstCta = i;
                else secondCta = i;
            }
            if (firstCta >= 0) slots[firstCta] = new(ctaX, toolY, ctaW, topH, true);
            if (secondCta >= 0) slots[secondCta] = new(ctaX, toolY + topH + 6, ctaW, botH, true);
        }
        else
        {
            // 窄视口优雅折行：若顶栏放不下「实时规划」，自动沉降到内容顶行右对齐，绝不与页签重叠
            int cols = w >= 500 ? 3 : 2;
            int gap = 6;
            int tw = (available - gap * (cols - 1)) / cols;
            int ty = clipTop + 10;
            if (!autoInHeader)
            {
                int autoIdx = IndexOf("autoReplan");
                if (autoIdx >= 0)
                {
                    int rw = Math.Min(available, Units(entries[autoIdx].Label, 14) + 34);
                    slots[autoIdx] = new(right - rw, clipTop + 4, rw, 28, true);
                    ty = clipTop + 36;
                }
            }
            int rowsCount = cols == 3 ? 2 : 3;
            int ctaH = !autoInHeader ? 36 : 40;
            int th = Math.Clamp((limit - ty - ctaH - 8 - gap * (rowsCount - 1)) / rowsCount, 48, 66);
            int col = 0;
            for (int i = 0; i < entries.Count; i++)
            {
                if (!entries[i].MapTool) continue;
                slots[i] = new(margin + col * (tw + gap), ty, tw, th, true);
                if (++col == cols) { col = 0; ty += th + gap; }
            }
            if (col != 0) ty += th + gap;
            ty += 4;
            int half = (available - 8) / 2;
            int cx = margin;
            for (int i = 0; i < entries.Count; i++)
            {
                if (!entries[i].PreviewAction) continue;
                slots[i] = new(cx, ty, half, ctaH, true);
                cx += half + 8;
            }
        }

        // 沉降命令底座：撤销 / 长按清空 / 退出选点（统一 L3 14px）
        int fx = margin;
        int fy = limit + 6;
        foreach (var key in new[] { "undo", "clear", "end" })
        {
            int idx = IndexOf(key);
            if (idx < 0) continue;
            string label = key == "clear" && !usingPad ? UiText.Get("清空") : entries[idx].Label;
            int iconPad = key == "end" ? 28 : 34;
            int fw = Units(label, 14) + iconPad;
            if (key == "end") fx += 12;
            slots[idx] = new(fx, fy, fw, 30, true);
            fx += fw + 10;
        }
        maxScroll = 0;
    }

    private void ArrangeNav(int w, int h, int margin, int right, int available)
    {
        footerHeight = 42;
        clipTop = headerHeight + 1;
        limit = h - footerHeight;
        bool autoInHeader = PlaceHeaderAutoReplan(right);

        bool wide = w >= 820;
        string[] navSlots = ["pause", "resume", "guide", "skip", "undoSkip"];
        int[] mainIdx = Enumerable.Range(0, entries.Count).Where(i => navSlots.Contains(entries[i].Key)).ToArray();

        if (wide)
        {
            int ctaW = Math.Min(200, Math.Max(168, available / 5));
            int railRight = right - ctaW - 22;
            bodyDividerX = railRight + 11;
            int railW = railRight - margin;
            int gap = 8;
            int sw = mainIdx.Length > 0 ? (railW - gap * (mainIdx.Length - 1)) / mainIdx.Length : railW;
            int toolY = clipTop + 12;
            int toolH = Math.Max(68, limit - clipTop - 24);
            int tx = margin;
            for (int k = 0; k < mainIdx.Length; k++)
            {
                int cw = k == mainIdx.Length - 1 ? railRight - tx : sw;
                slots[mainIdx[k]] = new(tx, toolY, cw, toolH, true);
                tx += cw + gap;
            }
            int ctaX = right - ctaW;
            int topH = Math.Min(44, (toolH - 6) * 58 / 100);
            int botH = toolH - topH - 6;
            int replan = IndexOf("replan"), stop = IndexOf("stop");
            if (replan >= 0) slots[replan] = new(ctaX, toolY, ctaW, topH, true);
            if (stop >= 0) slots[stop] = new(ctaX, toolY + topH + 6, ctaW, botH, true);
        }
        else
        {
            int cols = 2, gap = 6;
            int sw = (available - gap) / cols;
            int ty = clipTop + 10;
            if (!autoInHeader)
            {
                int autoIdx = IndexOf("autoReplan");
                if (autoIdx >= 0)
                {
                    int rw = Math.Min(available, Units(entries[autoIdx].Label, 14) + 34);
                    slots[autoIdx] = new(right - rw, clipTop + 4, rw, 28, true);
                    ty = clipTop + 36;
                }
            }
            int rowsCount = Math.Max(1, (mainIdx.Length + 1) / 2);
            int ctaH = !autoInHeader ? 36 : 40;
            int th = Math.Clamp((limit - ty - ctaH - 8 - gap * (rowsCount - 1)) / rowsCount, 48, 62);
            for (int k = 0; k < mainIdx.Length; k++)
                slots[mainIdx[k]] = new(margin + (k % cols) * (sw + gap), ty + (k / cols) * (th + gap), sw, th, true);
            ty += rowsCount * (th + gap) + 4;
            int half = (available - 8) / 2;
            int replan = IndexOf("replan"), stop = IndexOf("stop");
            if (replan >= 0) slots[replan] = new(margin, ty, half, ctaH, true);
            if (stop >= 0) slots[stop] = new(margin + half + 8, ty, half, ctaH, true);
        }

        int farm = IndexOf("farm");
        if (farm >= 0)
        {
            int fw = Units(entries[farm].Label, 14) + 38;
            slots[farm] = new(margin, limit + 6, fw, 30, true);
        }
        maxScroll = 0;
    }

    private void ArrangeHand(int w, int h, int margin, int right, int available)
    {
        footerHeight = 42;
        clipTop = headerHeight + 1;
        limit = h - footerHeight;
        bool wide = w >= 820;
        int commitIdx = IndexOf("handCommit"), discardIdx = IndexOf("handDiscard");
        int[] midIdx = Enumerable.Range(0, entries.Count).Where(i => i != commitIdx && i != discardIdx).ToArray();

        if (wide)
        {
            int nameW = Math.Min(290, available * 30 / 100);
            int ctaW = Math.Min(200, Math.Max(168, available / 5));
            int midLeft = margin + nameW + 20;
            int midRight = right - ctaW - 22;
            bodyDividerX = midRight + 11;
            int toolY = clipTop + 12;
            int toolH = Math.Max(68, limit - clipTop - 24);

            captions.Add(new(new(margin, toolY + 2, nameW, 20, true), UiText.Get("路线名称"), 13, false, null, true));
            editor = new(margin, toolY + 28, nameW, 38, true);

            if (midIdx.Length > 0)
            {
                int gap = 10;
                int mw = (midRight - midLeft - gap * (midIdx.Length - 1)) / midIdx.Length;
                int mx = midLeft;
                for (int k = 0; k < midIdx.Length; k++)
                {
                    int cw = k == midIdx.Length - 1 ? midRight - mx : mw;
                    slots[midIdx[k]] = new(mx, toolY, cw, toolH, true);
                    mx += cw + gap;
                }
            }

            int ctaX = right - ctaW;
            int topH = Math.Min(44, (toolH - 6) * 58 / 100);
            int botH = toolH - topH - 6;
            if (commitIdx >= 0) slots[commitIdx] = new(ctaX, toolY, ctaW, topH, true);
            if (discardIdx >= 0) slots[discardIdx] = new(ctaX, toolY + topH + 6, ctaW, botH, true);
        }
        else
        {
            int ty = clipTop + 10;
            editor = new(margin, ty, available, 36, true);
            ty += 44;
            if (midIdx.Length > 0)
            {
                int mw = (available - 8 * (midIdx.Length - 1)) / midIdx.Length;
                for (int k = 0; k < midIdx.Length; k++)
                    slots[midIdx[k]] = new(margin + k * (mw + 8), ty, mw, 66, true);
                ty += 74;
            }
            int half = (available - 8) / 2;
            if (commitIdx >= 0) slots[commitIdx] = new(margin, ty, half, 40, true);
            if (discardIdx >= 0) slots[discardIdx] = new(margin + half + 8, ty, half, 40, true);
        }
        maxScroll = 0;
    }

    private void ArrangeRoutes(int w, int h, int margin, int right, int available)
    {
        footerHeight = routeManageActive ? 52 : 46;
        limit = h - footerHeight;
        int y = headerHeight + 8;

        // 1. 有界单行合集导航栏（永不折行压垮正文区；多合集自动配 LT/RT 扳机徽章或键鼠 < > 翻页微钮）
        int listIdx = IndexOf("list");
        int autoIdx = IndexOf("autoRotate");
        string autoLabel = autoIdx >= 0
            ? (w < 580 ? UiText.Get("自动轮换") : entries[autoIdx].Label)
            : "";
        int listW = listIdx >= 0 ? Units(entries[listIdx].Label, 14) + 34 : 0;
        int autoW = autoIdx >= 0 ? Units(autoLabel, 14) + 34 : 0;
        if (listIdx >= 0) slots[listIdx] = new(right - listW, y, listW, 30, true);
        if (autoIdx >= 0) slots[autoIdx] = new(right - listW - autoW - 10, y, autoW, 30, true);
        int rightReserve = (listW > 0 ? listW + 8 : 0) + (autoW > 0 ? autoW + 14 : 0);
        int colRight = Math.Max(margin + 120, right - rightReserve);

        var colIndices = new List<int>();
        for (int i = 0; i < routesGridStart; i++)
            if (i != listIdx && i != autoIdx) colIndices.Add(i);

        bool multiCol = colIndices.Count > 1;
        int subGap = 6;
        int subTriggerW = 28;
        int tabsStart = margin;
        int tabsLimit = colRight;
        if (multiCol)
        {
            leftSubTrigger = new(margin, y + 3, subTriggerW, 24, true);
            tabsStart = margin + subTriggerW + subGap;
            tabsLimit = Math.Max(tabsStart + 60, colRight - subTriggerW - subGap);
        }

        int[] colWidths = new int[colIndices.Count];
        int totalColW = 0;
        for (int k = 0; k < colIndices.Count; k++)
        {
            colWidths[k] = Math.Max(54, Units(entries[colIndices[k]].Label, 14) + 20);
            totalColW += colWidths[k] + (k > 0 ? 6 : 0);
        }

        if (totalColW <= tabsLimit - tabsStart)
        {
            // 宽屏全部合集单行完整呈现
            int cx = tabsStart;
            for (int k = 0; k < colIndices.Count; k++)
            {
                slots[colIndices[k]] = new(cx, y, colWidths[k], 30, true);
                cx += colWidths[k] + 6;
            }
            if (multiCol)
                rightSubTrigger = new(Math.Min(colRight - subTriggerW, cx), y + 3, subTriggerW, 24, true);
            collectionsOverflow = false;
        }
        else if (colIndices.Count > 0)
        {
            // 窄屏/多合集模式：以当前激活合集为中心展示单行滑动窗口，两侧由 LT/RT（或 < >）完整遍历
            collectionsOverflow = true;
            if (multiCol)
                rightSubTrigger = new(colRight - subTriggerW, y + 3, subTriggerW, 24, true);
            int stripW = Math.Max(60, tabsLimit - tabsStart);
            int activePos = colIndices.FindIndex(idx => entries[idx].Active);
            if (activePos < 0) activePos = 0;
            collectionCounterText = $"{activePos + 1}/{colIndices.Count}";

            int leftIdx = activePos, rightIdx = activePos;
            int usedW = Math.Min(colWidths[activePos], stripW);
            // 优先围绕当前激活合集向左右扩展能完整放下的邻近合集
            while (true)
            {
                bool expanded = false;
                if (rightIdx + 1 < colIndices.Count && usedW + 6 + colWidths[rightIdx + 1] <= stripW)
                {
                    usedW += 6 + colWidths[++rightIdx];
                    expanded = true;
                }
                if (leftIdx - 1 >= 0 && usedW + 6 + colWidths[leftIdx - 1] <= stripW)
                {
                    usedW += 6 + colWidths[--leftIdx];
                    expanded = true;
                }
                if (!expanded) break;
            }

            if (leftIdx == rightIdx)
            {
                // 极窄空间仅容纳当前合集：铺满中段并在绘字时附带 N/M 序号，多合集窗口则不附加避免截断。
                singleCollectionOverflow = true;
                slots[colIndices[activePos]] = new(tabsStart, y, stripW, 30, true);
            }
            else
            {
                singleCollectionOverflow = false;
                int cx = tabsStart;
                for (int k = leftIdx; k <= rightIdx; k++)
                {
                    int cw = Math.Min(colWidths[k], tabsLimit - cx);
                    slots[colIndices[k]] = new(cx, y, cw, 30, true);
                    cx += cw + 6;
                }
            }
        }

        y += 38;
        // 路线页的常规通知与借用筛选反馈均已统一收口至底栏状态槽（筛选页底栏常态提醒），
        // 列表顶部坐标 clipTop 永久恒定，切换合集、启停导航或显示反馈均 0px 跳变。
        clipTop = y + 2;

        // 2. 双列黑曜石路线卡片网格（90px 高度匹配 L2 15px 主标题 + L4 13px 副标题 + 22px 真实图标）
        routesColumns = available >= 620 ? 2 : 1;
        int cardGapX = 12, cardGapY = 10;
        int cardW = (available - cardGapX * (routesColumns - 1)) / routesColumns;
        int cardH = 90;
        int gridY = clipTop + 8;
        int gridCount = routesFooterStart - routesGridStart;
        if (gridCount == 0)
        {
            string emptyMsg = state.SavedRoutes.Length == 0
                ? UiText.Get("还没有保存的路线。生成预览后可以保存，或点右下角「新建手绘路线」。")
                : UiText.Get("当前合集里还没有路线。");
            captions.Add(new(new(margin, gridY + 24, available, 32), emptyMsg, 14, false, null, true));
            maxScroll = 0;
        }
        else
        {
            for (int k = 0; k < gridCount; k++)
            {
                int col = k % routesColumns;
                int row = k / routesColumns;
                slots[routesGridStart + k] = new(margin + col * (cardW + cardGapX), gridY + row * (cardH + cardGapY), cardW, cardH);
            }
            int contentBottom = gridY + ((gridCount + routesColumns - 1) / routesColumns) * (cardH + cardGapY) + 4;
            maxScroll = Math.Max(0, contentBottom - limit);
        }

        // 3. 沉降操作底栏：管理锁定态显示专属目标名 + 安全操作组；浏览态保留原有底栏并动态避让手柄提示。
        if (routeManageActive && FindManagedRoute() is { } locked)
        {
            string routeName = string.IsNullOrWhiteSpace(locked.Name) ? locked.Id : locked.Name;
            manageTargetCaption = UiText.Format($"管理「{routeName}」· {locked.StopCount} 点");

            var manageButtons = new List<(int Index, int Width)>();
            int totalBtnW = 0;
            for (int i = routesFooterStart; i < entries.Count; i++)
            {
                // 32px 管理按钮内嵌 16px 精致键帽，两侧对称预留 34px（10px 边距 + 16px 键帽 + 8px 呼吸间隙），零贴字零横移。
                int pad = usingPad ? 68 : 26;
                int bw = Math.Min(available, Math.Max(usingPad ? 122 : 78, UnitsBold(entries[i].Label, 14) + pad));
                manageButtons.Add((i, bw));
                totalBtnW += bw + (manageButtons.Count > 1 ? 8 : 0);
            }

            // 右侧轻量退出位：手柄显示「(B) 退出」，键鼠渲染为可点击的「Esc 退出」微钮，不与实体操作按钮争主次。
            string exitText = UiText.Get("退出");
            int rightExitW = Math.Min(available / 2, usingPad ? Units(exitText, 13) + 30 : Units(exitText, 13) + 54);
            int minCaptionW = 148;
            bool singleRowManage = totalBtnW + rightExitW + minCaptionW + 24 <= available;
            if (singleRowManage)
            {
                footerHeight = 52;
                limit = h - footerHeight;
                int fy = limit + 10;
                routeManageExit = new(right - rightExitW, fy, rightExitW, 32, true);
                int rx = routeManageExit.X - 12;
                for (int k = manageButtons.Count - 1; k >= 0; k--)
                {
                    var (idx, bw) = manageButtons[k];
                    rx -= bw;
                    slots[idx] = new(rx, fy, bw, 32, true);
                    rx -= 8;
                }
            }
            else if (totalBtnW <= available)
            {
                footerHeight = 84;
                limit = h - footerHeight;
                routeManageExit = new(right - rightExitW, limit + 6, rightExitW, 28, true);
                int row2Y = limit + 42;
                int fx = margin;
                foreach (var (idx, bw) in manageButtons)
                {
                    slots[idx] = new(fx, row2Y, bw, 32, true);
                    fx += bw + 8;
                }
            }
            else
            {
                // 极窄屏自动折为多行按钮排布，严格保证所有按钮、文字与键帽在视口内零出界（P1-C）。
                var rowsPlan = new List<List<(int Index, int Width)>>();
                var currentRow = new List<(int Index, int Width)>();
                int rowW = 0;
                foreach (var btn in manageButtons)
                {
                    int needed = currentRow.Count == 0 ? btn.Width : rowW + 8 + btn.Width;
                    if (currentRow.Count > 0 && needed > available)
                    {
                        rowsPlan.Add(currentRow);
                        currentRow = [btn];
                        rowW = btn.Width;
                    }
                    else
                    {
                        currentRow.Add(btn);
                        rowW = needed;
                    }
                }
                if (currentRow.Count > 0) rowsPlan.Add(currentRow);

                footerHeight = 42 + rowsPlan.Count * 38 + 4;
                limit = h - footerHeight;
                routeManageExit = new(right - rightExitW, limit + 6, rightExitW, 28, true);
                for (int rIdx = 0; rIdx < rowsPlan.Count; rIdx++)
                {
                    int rowY = limit + 42 + rIdx * 38;
                    int fx = margin;
                    foreach (var (idx, bw) in rowsPlan[rIdx])
                    {
                        int clampedW = Math.Min(bw, Math.Max(1, right - fx));
                        slots[idx] = new(fx, rowY, clampedW, 32, true);
                        fx += clampedW + 8;
                    }
                }
            }
            if (gridCount > 0)
            {
                int contentBottom = gridY + ((gridCount + routesColumns - 1) / routesColumns) * (cardH + cardGapY) + 4;
                maxScroll = Math.Max(0, contentBottom - limit);
            }
            return;
        }

        int handIdx = IndexOf("page:hand");
        int handW = handIdx >= 0 ? Units(entries[handIdx].Label, 14) + (usingPad ? 58 : 48) : 0;
        var leftButtons = new List<(int Index, int Width)>();
        for (int i = routesFooterStart; i < entries.Count; i++)
        {
            if (i == handIdx) continue;
            int pad = 22;
            leftButtons.Add((i, Units(entries[i].Label, 14) + pad));
        }

        // 手柄浏览态左侧预留清晰按键提示（A 指引 · X 管理路线），键鼠态紧贴左缘排布（若有未保存预览则展示「保存预览」）。
        int singleRowStart = usingPad ? margin + 188 : margin;
        int singleRowEnd = singleRowStart;
        foreach (var (_, bw) in leftButtons)
            singleRowEnd += bw + 10;
        bool needsWrap = singleRowEnd > right - handW - 6;

        if (!needsWrap)
        {
            int fy = limit + 7;
            if (handIdx >= 0) slots[handIdx] = new(right - handW, fy, handW, 32, true);
            int fx = singleRowStart;
            foreach (var (idx, bw) in leftButtons)
            {
                slots[idx] = new(fx, fy, bw, 32, true);
                fx += bw + 10;
            }
        }
        else
        {
            footerHeight = 86;
            limit = h - footerHeight;
            if (gridCount > 0)
            {
                int contentBottom = gridY + ((gridCount + routesColumns - 1) / routesColumns) * (cardH + cardGapY) + 4;
                maxScroll = Math.Max(0, contentBottom - limit);
            }
            int row1Y = limit + 8;
            int row2Y = limit + 46;
            int fx = margin;
            int curY = row1Y;
            foreach (var (idx, bw) in leftButtons)
            {
                if (fx > margin && fx + bw > right) { fx = margin; curY = row2Y; }
                slots[idx] = new(fx, curY, Math.Min(bw, right - fx), 30, true);
                fx += bw + 8;
            }
            if (handIdx >= 0)
            {
                int hw = Math.Min(handW, right - margin);
                slots[handIdx] = new(right - hw, row2Y, hw, 30, true);
            }
        }
    }

    private int ArrangeEnemy(int w, int h, int margin, int right, int available)
    {
        footerHeight = 56;
        clipTop = headerHeight + 1;
        limit = h - footerHeight;

        int cols = Math.Clamp((available + 8) / (filters.English ? 220 : 204), 1, 4);
        if (!filters.English && available >= 320) cols = Math.Max(2, cols);
        int cell = (available - 8 * (cols - 1)) / cols;
        int cardH = filters.English ? 50 : 44;
        int i = 0, y = clipTop + 10;
        foreach (var group in filters.Catalog.EnemyOptions.GroupBy(o => o.Facet))
        {
            captions.Add(new(new(margin, y, available, 22), EnemyFilter.Heading(group.Key, filters.English), 13, false, null, true));
            y += 26;
            int offset = 0;
            foreach (var _ in group)
            {
                slots[i++] = new(margin + (offset % cols) * (cell + 8), y + (offset / cols) * (cardH + 8), cell, cardH);
                ++offset;
            }
            y += ((offset + cols - 1) / cols) * (cardH + 8) + 8;
        }

        // 底栏左「长按重置条件」、右「应用筛选」
        int resetW = Math.Min(filters.English ? 196 : 186, (available - 12) * 42 / 100);
        int applyW = Math.Min(filters.English ? 230 : 220, available - resetW - 12);
        int by = limit + 9;
        slots[i++] = new(margin, by, resetW, 38, true);
        slots[i] = new(right - applyW, by, applyW, 38, true);
        return y;
    }

    private int ArrangeFilter(int w, int h, int margin, int right, int available)
    {
        footerHeight = 42;
        limit = h - footerHeight;
        int x = margin, y = headerHeight + 10;
        bool english = filters.English;

        void Tool(string key, int span)
        {
            int idx = IndexOf(key);
            if (idx < 0) return;
            span = Math.Min(span, available);
            if (x > margin && x + span > right) { x = margin; y += 40; }
            slots[idx] = new(x, y, span, 34, true);
            x += span + 8;
        }

        // 第 1 行工具条（统一 L3 14px）：搜索框 + 分类 + 声骸/预设 + 仅看已选 + 查漏补缺 + 全选/取消
        // 结果汇总移入顶栏右对齐遥测区，确保中英文及「敌人」分类在 1020px 宽屏下始终稳居单行、切分类 0px 垂直跳变。
        bool enemy = IndexOf("enemy") >= 0;
        Tool("search", Math.Min(english ? (enemy ? 176 : 220) : (enemy ? 196 : 216), available));
        editor = slots[IndexOf("search")];
        int clear = IndexOf("clear-search");
        if (clear >= 0) slots[clear] = new(editor.End - 28, editor.Y, 28, 34, true);

        Tool("categories", enemy ? (english ? 118 : 112) : english ? 164 : 132);
        Tool("enemy", english ? 128 : 114);
        Tool("preset", 148);
        Tool("selected", english ? 116 : 96);
        Tool("gapFill", english ? 98 : 96);

        if (enemy && enemyFilter.Count > 0)
        {
            x = margin;
            y += 40;
            foreach (var chip in entries.Where(e => e.Key.StartsWith("remove:", StringComparison.Ordinal) || e.Key == "clearEnemy"))
                Tool(chip.Key, Math.Min(available, Units(chip.Label, 14) + 24));
        }

        // 批量按钮按 L3 14px 文案宽度自适应，绝不拥挤或截断
        int enableIdx = IndexOf("enable"), disableIdx = IndexOf("disable");
        Tool("enable", enableIdx >= 0 ? Math.Max(92, Units(entries[enableIdx].Label, 14) + 24) : 96);
        Tool("disable", disableIdx >= 0 ? Math.Max(92, Units(entries[disableIdx].Label, 14) + 24) : 96);
        Tool("warning", 84);
        Tool("retry", 84);

        // 同步异常、查漏补缺说明与借用筛选提醒统一复用到沉降底栏状态槽，彻底消除勾选点位/开关查漏补缺时的网格跳变。
        y += 42;

        // 极小窗口时允许工具区一并滚动，避免遮住结果网格。
        if (y > limit - 84)
        {
            for (int i = 0; i < gridStart; i++) slots[i] = slots[i] with { Pinned = false };
            editor = editor with { Pinned = false };
            for (int i = 0; i < captions.Count; i++) captions[i] = captions[i] with { Area = captions[i].Area with { Pinned = false } };
            clipTop = headerHeight + 1;
        }
        else clipTop = y;

        bool menu = groupPage.Length > 0;
        columns = menu ? 1 : Math.Max(1, (available + 10) / 236);
        int cell = menu ? Math.Min(310, available) : (available - 10 * (columns - 1)) / columns;
        int start = menu ? Math.Min(right - cell, slots[IndexOf(groupPage)].X) : margin;
        int rowH = menu ? 38 : 78;
        int rowGap = menu ? 4 : 10;
        int gridY = y + 8;

        for (int i = gridStart; i < entries.Count; i++)
        {
            int offset = i - gridStart;
            slots[i] = new(start + (offset % columns) * (cell + 10), gridY + (offset / columns) * (rowH + rowGap), cell, rowH);
        }
        if (entries.Count > gridStart) return slots[^1].Bottom + 8;
        captions.Add(new(new(margin, gridY + 18, available, 28), filters.EmptyResults, 14, false, null, true));
        return gridY + 48;
    }
}
