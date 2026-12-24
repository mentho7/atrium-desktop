#include "app_runtime.h"
#include "shell/stock_refresh.h"
#include "ui/menu_bar.h"
#include "ui/control_center.h"

#include <algorithm>
#include <future>

namespace atrium {
namespace {
constexpr UINT_PTR kStockTimer = 0x5b;
StockRefresh schedule;
std::vector<StockQuote> quotes;
std::vector<std::wstring> fields;
std::future<std::vector<StockQuote>> stockRequest;
int interval = 5;

void Render()
{
    ForMenuBars([](MenuBar& bar) { bar.SetStocks(quotes, fields); });
    if (g_app.control && g_app.control->Visible() && g_app.control->CurrentPanel() == ControlCenter::Panel::Stock) {
        const auto quote = std::ranges::find(quotes, g_app.control->StockSymbol(), &StockQuote::code);
        if (quote != quotes.end())
            g_app.control->UpdateStock(*quote);
        else
            g_app.control->Close();
    }
}

void CALLBACK Poll(HWND host, UINT, UINT_PTR, DWORD);

void CheckQuotes(HWND host)
{
    KillTimer(host, kStockTimer);
    if (quotes.empty())
        return;
    if (stockRequest.valid()) {
        if (stockRequest.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            SetTimer(host, kStockTimer, 150, Poll);
            return;
        }
        auto result = stockRequest.get();
        for (auto& quote : quotes) {
            auto match = std::ranges::find(result, quote.code, &StockQuote::code);
            if (match != result.end() && match->time >= quote.time)
                quote = std::move(*match);
            else
                quote.stale = true;
        }
        Render();
    }
    SYSTEMTIME local{};
    GetLocalTime(&local);
    const UINT elapsedToday = ((local.wHour * 60 + local.wMinute) * 60 + local.wSecond) * 1000 + local.wMilliseconds;
    const auto now = GetTickCount64();
    if (const auto delay = schedule.Delay(elapsedToday, now)) {
        SetTimer(host, kStockTimer, delay, Poll);
        return;
    }
    std::vector<std::wstring> codes;
    for (const auto& quote : quotes)
        codes.push_back(quote.code);
    schedule.Started(now, interval);
    stockRequest = std::async(std::launch::async, FetchStocks, std::move(codes));
    SetTimer(host, kStockTimer, 150, Poll);
}

void CALLBACK Poll(HWND host, UINT, UINT_PTR, DWORD) { CheckQuotes(host); }
} // namespace

void RefreshStocks()
{
    if (!g_app.host || quotes.empty())
        return;
    schedule.Request();
    CheckQuotes(g_app.host);
}

void SyncStocks(const Settings& settings, bool active)
{
    fields = settings.stockFields;
    std::vector<StockQuote> next;
    // Settings normalizes and deduplicates each list. Index and equity symbols are disjoint.
    if (active) {
        auto append = [&](const std::wstring& code) {
            auto prev = std::ranges::find(quotes, code, &StockQuote::code);
            next.push_back(prev == quotes.end() ? StockQuote{code, {}, L"—", L"—", {}} : *prev);
        };
        for (const auto& code : settings.stockIndices)
            append(code);
        for (const auto& code : settings.stockCodes)
            append(code);
    }
    const bool changed = quotes != next || interval != settings.stockRefreshSeconds;
    interval = settings.stockRefreshSeconds;
    quotes = std::move(next);
    Render();
    if (changed && g_app.host) {
        schedule = {};
        CheckQuotes(g_app.host);
    }
}
} // namespace atrium
