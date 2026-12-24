#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace atrium {
inline constexpr std::wstring_view kStockIndices[] = {L"sh000300", L"sh000001", L"usIXIC"};

namespace stock {
inline constexpr int kOpenMinute = 570, kMorningClose = 690, kAfternoonOpen = 780;
constexpr bool Adjacent(int previous, int minute, bool nasdaq)
{
    return minute == previous + 1 || (!nasdaq && previous == kMorningClose && minute == kAfternoonOpen + 1);
}
constexpr const wchar_t* IndexLabel(std::wstring_view code)
{
    if (code == kStockIndices[0])
        return L"CSI 300";
    if (code == kStockIndices[1])
        return L"SSE Composite";
    if (code == kStockIndices[2])
        return L"Nasdaq Composite";
    return nullptr;
}
}

struct StockQuote {
    std::wstring code, name, price, percent, time;
    bool stale = false;
    double previousClose{};
    bool operator==(const StockQuote&) const = default;
};

struct StockPricePoint {
    int minute{};
    double price{}, volume{-1}, amount{-1}, vwap{};
};

struct StockIntraday {
    std::wstring date;
    std::vector<StockPricePoint> points;
};

std::string FetchStockChart(const std::wstring& code);
StockIntraday ParseStockChart(const std::string& bytes, const std::wstring& code);
std::wstring StockCode(std::wstring input);
std::vector<StockQuote> ParseStockQuotes(const std::string& bytes);
std::vector<StockQuote> FetchStocks(const std::vector<std::wstring>& codes);
}
