// Compile the real hook in this translation unit to drive it with synthetic
// foreground state on the probe's private desktop. No global input is sent.
#include "../../IMao-Core/src/ImguiDraw/Items/DrawMarkerInteraction.cpp"

void CheckMapInput(HWND reader) {
    auto require=[](bool ok,const char* message) { if (!ok) throw std::runtime_error(message); };
    RECT bounds{};
    require(GetWindowRect(reader,&bounds)!=FALSE,"reader bounds");
    POINT inside{bounds.left+8,bounds.top+8}, outside{bounds.right+45,bounds.top+8};
    game=CreateWindowExW(0,L"STATIC",L"Game",WS_POPUP|WS_VISIBLE,bounds.left,bounds.top,
        bounds.right-bounds.left+100,bounds.bottom-bounds.top,nullptr,nullptr,nullptr,nullptr);
    require(game!=nullptr,"test game");
    auto send=[](WPARAM message,POINT pt,bool focused=true,HWND foreground=nullptr) {
        MSLLHOOKSTRUCT info{};
        info.pt=pt;
        regionsAt=Clock::now();
        return HandleMouseInput(HC_ACTION,message,reinterpret_cast<LPARAM>(&info),focused,foreground);
    };
    selected="42";
    mapInteractive=true;
    auto region=[](POINT p) {return MarkerHitRegion{p.x-4.,p.y-4.,p.x+4.,p.y+4.,"p:42"};};
    for (bool foreground:{false,true}) for (bool marker:{false,true}) {
        regions.clear();
        if (marker) regions.push_back(region(inside));
        for (auto message:{WM_LBUTTONDOWN,WM_RBUTTONDOWN,WM_MOUSEWHEEL,WM_MOUSEHWHEEL}) {
            send(message,inside,foreground);
            require(!leftCapture.owned && !rightCapture.owned && !dismissRequested && mapInteractive,
                "reader input leaked to the map");
        }
    }
    const auto registration=DrawItemBase::VisibleGuideWindow();
    displayedProfile=DrawItemBase::MarkerProfile();
    auto browse=[&] {
        regions={region(outside)};
        require(GuideBrowsing(reader),"registered guide permits browsing");
        require(send(WM_LBUTTONDOWN,outside,false,reader)==1 && leftCapture.owned,
            "first marker press while the guide is foreground must not reach the game");
        send(WM_MOUSEMOVE,outside,false,reader);
        require(send(WM_LBUTTONUP,outside,false,reader)==1 && clicks.size()==1 &&
            clicks.front().target=="p:42" && !clicks.front().right && !clicks.front().planning,
            "guide focus preserves one complete marker selection");
        clicks.clear();
        send(WM_RBUTTONDOWN,outside,false,reader);
        require(!rightCapture.owned,"guide focus does not authorize a completion write");
        send(WM_LBUTTONDOWN,outside,false);
        require(!leftCapture.owned,"unrelated foreground cannot claim a marker");
    };
    browse();
    const auto image=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"Image",WS_POPUP|WS_VISIBLE,
        outside.x-8,outside.y-8,36,36,nullptr,nullptr,nullptr,nullptr);
    require(image!=nullptr,"test image");
    DrawItemBase::SetGuideWindow(image,{{"picture",true},{"guideHwnd",reinterpret_cast<uintptr_t>(reader)}});
    int rectangles=0;
    VisitGuideRects([&](const RECT&){++rectangles;});
    require(rectangles==2 && CoveredByWindow(inside) && CoveredByWindow(outside),
        "picture and reader remain protected together");
    DrawItemBase::SetGuideWindow(reader,registration);
    DestroyWindow(image);
    browse();
    planningBinding.panel=region(outside);
    send(WM_MOUSEWHEEL,outside);
    send(WM_LBUTTONDOWN,outside);
    require(!dismissRequested && mapInteractive,"tools panel leaked a wheel or click");
    planningBinding.panel={};
    regions={region(outside)};
    send(WM_LBUTTONDOWN,outside);
    require(leftCapture.owned,"map marker still owns mouse down");
    require(send(WM_LBUTTONUP,inside)==1 && !leftCapture.owned && clicks.empty(),
        "map-owned mouse up must be swallowed without committing over the reader");
    DrawMarkerInteraction::Clear();
    require(!mapInteractive && regions.empty(),"missing frame disables old hit regions immediately");
    mapInteractive=true;
    send(WM_LBUTTONDOWN,outside);
    require(dismissRequested && dismissRequested->at("reason")=="map-blank" &&
        dismissRequested->at("selectionGeneration")==registration.at("selectionGeneration"),
        "clicking the unobscured map still requests dismissal of the registered guide");
    dismissRequested.reset();
    activeMapSelectionId=81;
    DrawMarkerInteraction::Clear();
    require(activeMapSelectionId==81,"a missing frame retains the identity needed for a later explicit cancel");
    activeMapSelectionId=0;
    DestroyWindow(game);
    game=nullptr;
}
