using IMao_WinUI.Core.Helpers;
using Microsoft.UI.Xaml.Markup;

namespace IMao_WinUI.Helpers;

/// <summary>Resolves only explicit XAML literals. Bindings and player-entered text pass through untouched.</summary>
[MarkupExtensionReturnType(ReturnType = typeof(string))]
public sealed class LocalizedExtension : MarkupExtension
{
    public string Source { get; set; } = string.Empty;

    protected override object ProvideValue() => UiText.Get(Source);
}
