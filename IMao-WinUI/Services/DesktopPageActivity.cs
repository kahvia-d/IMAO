#nullable enable
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;

namespace IMao_WinUI.Services;

// Only desktop presentation is suspended. Keep the navigation stack, editing
// state and core subscriptions alive. In-game windows have their own lifetime.
internal static class DesktopPageActivity
{
    internal static bool Active { get; private set; } = true;
    internal static event Action? Changed;

    internal static void Observe(Window window)
    {
        var appWindow=window.AppWindow;
        void Refresh(AppWindow sender, AppWindowChangedEventArgs args) => Update();
        void Update()
        {
            bool visible=appWindow.IsVisible &&
                appWindow.Presenter is not OverlappedPresenter { State: OverlappedPresenterState.Minimized };
            if (Active==visible) return;
            Active=visible;
            Changed?.Invoke();
        }
        appWindow.Changed+=Refresh;
        window.Closed+=(_,_)=>appWindow.Changed-=Refresh;
        Update();
    }
}
