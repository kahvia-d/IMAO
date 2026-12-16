using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace IMao_WinUI.Views;

public sealed partial class LanguageRestartDialog : ContentDialog
{
    public LanguageRestartDialog(string target, bool canRestart)
    {
        InitializeComponent();
        Language = target;
        bool english = target == "en-US";
        Title = english ? "Switch to English" : "切换到简体中文";
        if (canRestart)
        {
            Message.Text = english
                ? "IMao will use English the next time it starts.\nRestarting now will end your current session."
                : "语言设置已保存，重启 IMao 后生效。立即重启将结束当前会话。";
            PrimaryButtonText = english ? "Restart now" : "立即重启";
            CloseButtonText = english ? "Later" : "稍后";
        }
        else
        {
            Message.Text = ManualInstructions(target);
            CloseButtonText = english ? "OK" : "知道了";
        }

        // WinUI accents the default button. Keep Enter on Later and the accent on Restart now.
        Opened += (_, _) =>
        {
            if (GetTemplateChild("CloseButton") is Button close)
            {
                close.Style = CloseButtonStyle;
                close.Focus(FocusState.Programmatic);
            }
        };
    }

    internal static string ManualInstructions(string target) => target == "en-US"
        ? "Quit IMao completely and reopen it to use English."
        : "请完全退出并重新打开 IMao，界面将切换到简体中文。";
}
