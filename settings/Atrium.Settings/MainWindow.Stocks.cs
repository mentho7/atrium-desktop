using System.Globalization;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.UI;
using VirtualKey = Windows.System.VirtualKey;

namespace Atrium.Settings;

public sealed partial class MainWindow
{
    private readonly Dictionary<string, StockPreview> _stockPreview = [];
    private readonly HashSet<string> _failedStockQuotes = [];
    private SegmentTrack _stockInterval = null!;
    private string? _validatedCode;
    private bool _loadingStocks;
    private bool _refreshStockRowsAgain;

    private void InitStocks()
    {
        _stockInterval = Segments("stockinterval",
            [("5 s", "5"), ("30 s", "30"), ("1 min", "60"), ("5 min", "300")],
            tag => CurrentSettings.StockRefreshSeconds = int.Parse(tag, CultureInfo.InvariantCulture));
        SideMenuBar.StockIntervalRow.Children.Add(Row("Refresh interval", _stockInterval));

        foreach (var box in SideMenuBar.StockFields.Children.OfType<CheckBox>())
        {
            box.Click += (_, _) =>
            {
                if (_loading) return;
                Set(s => s.StockFields = CheckedStockChoices(SideMenuBar.StockFields));
                LoadStockChoices(SideMenuBar.StockFields, CurrentSettings.StockFields, requireOne: true);
                RefreshMenuBarPreview();
            };
        }
        foreach (var box in SideMenuBar.StockIndices.Children.OfType<CheckBox>())
        {
            box.Click += (_, _) =>
            {
                if (_loading) return;
                Set(s => s.StockIndices = CheckedStockChoices(SideMenuBar.StockIndices));
                DrawStocks();
                _ = RefreshStockRowsAsync();
            };
        }
        SideMenuBar.StockInput.TextChanged += (_, _) =>
        {
            _validatedCode = null;
            SideMenuBar.StockAdd.Content = Loc.T("Add");
            ShowStockMessage("");
        };
        SideMenuBar.StockInput.KeyDown += (_, e) =>
        {
            if (e.Key != VirtualKey.Enter || !SideMenuBar.StockAdd.IsEnabled) return;
            e.Handled = true;
            _ = AddStockAsync();
        };
        SideMenuBar.StockAdd.Click += (_, _) => _ = AddStockAsync();
        SideMenuBar.StockRefresh.Click += (_, _) => _ = RefreshStockRowsAsync(force: true);
    }

    private void ScrollToStockSettings() =>
        DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, () =>
        {
            if (_mains[_page] == MainMenuBar)
            {
                SideMenuBar.StocksSwitch.StartBringIntoView(new BringIntoViewOptions
                {
                    VerticalAlignmentRatio = 0,
                    AnimationDesired = false,
                });
            }
        });

    private void LoadStockSettings()
    {
        Check(_stockInterval, CurrentSettings.StockRefreshSeconds.ToString(CultureInfo.InvariantCulture));
        LoadStockChoices(SideMenuBar.StockFields, CurrentSettings.StockFields, requireOne: true);
        LoadStockChoices(SideMenuBar.StockIndices, CurrentSettings.StockIndices);
        DrawStocks();
        UpdateStockSettingsVisibility();
    }

    private static List<string> CheckedStockChoices(StackPanel choices) =>
        [.. choices.Children.OfType<CheckBox>().Where(box => box.IsChecked == true).Select(box => (string)box.Tag)];

    private static void LoadStockChoices(StackPanel choices, List<string> selected, bool requireOne = false)
    {
        foreach (var box in choices.Children.OfType<CheckBox>())
        {
            bool chosen = selected.Contains((string)box.Tag);
            box.IsChecked = chosen;
            box.IsEnabled = !requireOne || !chosen || selected.Count > 1;
        }
    }

    private void UpdateStockSettingsVisibility()
    {
        bool enabled = CurrentSettings.MenuBarItems.Contains("stocks");
        SideMenuBar.StockSettings.Visibility = enabled ? Visibility.Visible : Visibility.Collapsed;
        if (enabled) _ = RefreshStockRowsAsync();
    }

    private IEnumerable<string> StockQuoteSymbols() => CurrentSettings.StockIndices.Concat(CurrentSettings.StockCodes);

    private async Task AddStockAsync()
    {
        string? code = BarSettings.StockSymbol(SideMenuBar.StockInput.Text.Trim());
        if (code == null || CurrentSettings.StockCodes.Contains(code))
        {
            ShowStockMessage(Loc.T("Enter a new A-share code"));
            return;
        }
        if (_validatedCode == code)
        {
            Set(s => s.StockCodes.Add(code));
            SideMenuBar.StockInput.Text = "";
            DrawStocks();
            return;
        }
        SideMenuBar.StockAdd.IsEnabled = false;
        ShowStockMessage(Loc.T("Loading…"));
        var quotes = await StockPreview.ReadAsync([code]);
        if (_session.Closed) return;
        SideMenuBar.StockAdd.IsEnabled = true;
        if (BarSettings.StockSymbol(SideMenuBar.StockInput.Text.Trim()) != code) return;
        if (!quotes.TryGetValue(code, out var quote))
        {
            ShowStockMessage(Loc.T("Check the stock code or connection"));
            return;
        }
        _stockPreview[code] = quote;
        _failedStockQuotes.Remove(code);
        _validatedCode = code;
        ShowStockMessage(quote.Name);
        SideMenuBar.StockAdd.Content = Loc.T("Confirm");
    }

    private void ShowStockMessage(string message)
    {
        SideMenuBar.StockMessage.Text = message;
        SideMenuBar.StockMessage.Visibility = message.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private async Task RefreshStockRowsAsync(bool force = false)
    {
        if (SideMenuBar.StockSettings.Visibility != Visibility.Visible) return;
        if (_loadingStocks)
        {
            _refreshStockRowsAgain = true;
            return;
        }
        string[] codes = [.. StockQuoteSymbols().Where(code => force || !_stockPreview.ContainsKey(code))];
        if (codes.Length == 0) return;
        _loadingStocks = true;
        SideMenuBar.StockRefresh.IsEnabled = false;
        ShowStockStatus(Loc.T("Loading…"));
        var coreRefresh = force && _client.Connected ? _client.RefreshStocksAsync() : Task.CompletedTask;
        var updated = await StockPreview.ReadAsync(codes);
        await coreRefresh;
        _loadingStocks = false;
        if (_session.Closed) return;
        foreach (var (code, quote) in updated)
        {
            if (!_stockPreview.TryGetValue(code, out var previous) || quote.Time >= previous.Time)
                _stockPreview[code] = quote;
        }
        foreach (string code in codes)
        {
            if (updated.ContainsKey(code)) _failedStockQuotes.Remove(code);
            else _failedStockQuotes.Add(code);
        }
        DrawStocks();
        if (_refreshStockRowsAgain)
        {
            _refreshStockRowsAgain = false;
            _ = RefreshStockRowsAsync();
        }
    }

    private void ShowStockStatus(string status)
    {
        SideMenuBar.StockStatus.Text = status;
        SideMenuBar.StockStatus.Visibility = status.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void DrawStocks()
    {
        var rows = SideMenuBar.StockRows.Children;
        rows.Clear();
        var codes = CurrentSettings.StockCodes;
        DateTime? oldest = null;
        for (int index = 0; index < codes.Count; index++)
        {
            string code = codes[index];
            _stockPreview.TryGetValue(code, out var quote);
            if (quote != null && (oldest == null || quote.Time < oldest)) oldest = quote.Time;
            string name = quote?.Name ?? code[2..];
            var ticker = Text(name, "RowTitleStyle");
            ticker.TextTrimming = TextTrimming.CharacterEllipsis;
            var identity = new StackPanel { Children = { ticker } };
            if (quote != null) identity.Children.Add(Text(code[2..], "RowNoteStyle"));

            var price = new StackPanel { HorizontalAlignment = HorizontalAlignment.Right };
            price.Children.Add(Tabular(Text(quote?.Price ?? "—", "RowTitleStyle")));
            price.Children.Add(Tabular(Text(quote?.Change ?? "—", "RowNoteStyle")));

            var buttons = new ListReorderButtons
            {
                VerticalAlignment = VerticalAlignment.Center,
                CanUp = index > 0,
                CanDown = index + 1 < codes.Count,
                UpName = Loc.T("Move up") + " " + name,
                DownName = Loc.T("Move down") + " " + name,
                RemoveName = Loc.T("Remove") + " " + name,
            };
            buttons.MoveUp += (_, _) => EditStock(code, -1);
            buttons.MoveDown += (_, _) => EditStock(code, 1);
            buttons.Remove += (_, _) => EditStock(code, 0);

            var row = new Grid
            {
                ColumnSpacing = 8,
                Padding = new Thickness(0, 8, 0, 8),
                BorderBrush = Tokens.Brush("SeparatorBrush"),
                BorderThickness = new Thickness(0, 1, 0, 0),
                ColumnDefinitions =
                {
                    new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) },
                    new ColumnDefinition { Width = GridLength.Auto },
                    new ColumnDefinition { Width = GridLength.Auto },
                },
                Children = { identity, price, buttons },
            };
            Grid.SetColumn(price, 1);
            Grid.SetColumn(buttons, 2);
            rows.Add(row);
        }
        if (codes.Count == 0) rows.Add(Text(Loc.T("No stocks added"), "RowNoteStyle"));
        SideMenuBar.StockRefresh.IsEnabled = !_loadingStocks && StockQuoteSymbols().Any();
        if (!_loadingStocks)
        {
            string status = StockQuoteSymbols().Any(_failedStockQuotes.Contains) ? Loc.T("Quote update failed") : "";
            if (oldest is DateTime time)
            {
                string stamp = Loc.T("Quote time") + "  " + time.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);
                status = status.Length == 0 ? stamp : status + "\n" + stamp;
            }
            ShowStockStatus(status);
        }
        RefreshMenuBarPreview();
    }

    private void EditStock(string code, int step)
    {
        Set(s =>
        {
            var list = s.StockCodes;
            int from = list.IndexOf(code);
            if (from < 0) return;
            if (step == 0) list.RemoveAt(from);
            else if (from + step >= 0 && from + step < list.Count)
                (list[from], list[from + step]) = (list[from + step], list[from]);
        });
        DrawStocks();
    }

    private void PreviewStocks(StackPanel right, Color ink)
    {
        if (!StockQuoteSymbols().Any()) right.Children.Add(MenuBarText(Loc.T("Stocks"), ink));
        var fields = CurrentSettings.StockFields;
        bool showName = fields.Contains("name"), showCode = fields.Contains("code"), showChange = fields.Contains("change");
        bool showPrice = fields.Contains("price");
        foreach (string code in CurrentSettings.StockIndices.Concat(CurrentSettings.StockCodes.Take(3)))
        {
            var group = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            _stockPreview.TryGetValue(code, out var quote);
            string? indexName = code switch
            {
                "sh000300" => Loc.T("CSI 300"),
                "sh000001" => Loc.T("SSE Composite"),
                "usIXIC" => Loc.T("Nasdaq Composite"),
                _ => null,
            };
            if (indexName != null) group.Children.Add(MenuBarText(indexName, ink));
            else if (showName && (quote != null || !showCode)) group.Children.Add(MenuBarText(quote?.Name ?? code[2..], ink));
            if (indexName == null && showCode) group.Children.Add(MenuBarText(code[2..], ink));
            if (indexName != null || showPrice) group.Children.Add(MenuBarText(quote?.Price ?? "—", ink));
            if (indexName != null || showChange)
            {
                string change = quote?.Change ?? "—";
                var color = _failedStockQuotes.Contains(code) ? ink
                    : change.StartsWith('+') ? Color.FromArgb(255, 240, 68, 68)
                    : change.StartsWith('-') ? Color.FromArgb(255, 8, 183, 122) : ink;
                group.Children.Add(MenuBarText(change, color));
            }
            right.Children.Add(group);
        }
        if (CurrentSettings.StockCodes.Count > 3) right.Children.Add(MenuBarText("+" + (CurrentSettings.StockCodes.Count - 3), ink));
    }
}
