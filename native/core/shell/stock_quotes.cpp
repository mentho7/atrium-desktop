#include "stock_quotes.h"
#include "utf8_util.h"

#include <windows.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <memory>
#include <string_view>

namespace atrium {
std::wstring StockCode(std::wstring input)
{
    if (input.size() != 6 && input.size() != 8)
        return {};
    const auto digits = input.substr(input.size() - 6);
    if (digits.find_first_not_of(L"0123456789") != std::wstring::npos)
        return {};
    std::wstring market;
    if (digits.starts_with(L"60") || digits.starts_with(L"688") || digits.starts_with(L"689"))
        market = L"sh";
    else if (digits.starts_with(L"00") || digits.starts_with(L"30"))
        market = L"sz";
    else if (digits.starts_with(L"920") || digits.front() == L'8' || digits.front() == L'4')
        market = L"bj";
    if (market.empty() || (input.size() == 8 && _wcsnicmp(input.c_str(), market.c_str(), 2) != 0))
        return {};
    return market + digits;
}

namespace {
bool IsQuoteSymbol(const std::wstring& code)
{
    return std::ranges::find(kStockIndices, code) != std::end(kStockIndices) || (!code.empty() && StockCode(code) == code);
}

bool Number(std::string_view field, double& value)
{
    if (field.empty())
        return false;
    auto end = field.data() + field.size();
    auto result = std::from_chars(field.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(value) && std::abs(value) < 1e8;
}

bool ValidTimestamp(std::wstring_view time)
{
    if (time.size() != 14 || time.find_first_not_of(L"0123456789") != time.npos)
        return false;
    auto pair = [&](size_t i) { return WORD((time[i] - L'0') * 10 + time[i + 1] - L'0'); };
    SYSTEMTIME value{WORD(pair(0) * 100 + pair(2)), pair(4), 0, pair(6), pair(8), pair(10), pair(12), 0};
    FILETIME fileTime{};
    return SystemTimeToFileTime(&value, &fileTime) != 0;
}

std::wstring Decode(std::string_view field)
{
    if (field.empty() || field.size() > 128)
        return {};
    wchar_t text[128];
    int count = MultiByteToWideChar(936, MB_ERR_INVALID_CHARS, field.data(), int(field.size()), text, 128);
    return {text, size_t(count)};
}

using HttpHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

struct MarketConnection {
    HttpHandle session{WinHttpOpen(L"Atrium", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0), WinHttpCloseHandle};
    HttpHandle handle{nullptr, WinHttpCloseHandle};

    explicit MarketConnection(const wchar_t* host)
    {
        if (session && WinHttpSetTimeouts(session.get(), 3000, 3000, 4000, 4000))
            handle.reset(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    }
    std::string Get(const std::wstring& path) const;
};

std::string MarketConnection::Get(const std::wstring& path) const
{
    HttpHandle request(WinHttpOpenRequest(handle.get(), L"GET", path.c_str(), nullptr, nullptr, nullptr,
                                          WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH), WinHttpCloseHandle);
    DWORD status{}, size = sizeof(status);
    if (!request || !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr) ||
        !WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr) || status != 200)
        return {};
    std::string bytes;
    char buffer[8192];
    while (bytes.size() < 1024 * 1024) {
        DWORD count{};
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count))
            return {};
        if (!count)
            return bytes;
        bytes.append(buffer, count);
    }
    return {};
}

StockIntraday ParseSinaIntraday(const std::string& bytes, const std::wstring& code)
{
    const bool nasdaq = code == L"usIXIC";
    namespace json = winrt::Windows::Data::Json;
    if (bytes.empty())
        return {};
    const auto body = Utf8ToWide(bytes);
    json::JsonArray rows{nullptr};
    if (nasdaq) {
        json::JsonArray::TryParse(body, rows);
    } else {
        json::JsonObject root{nullptr};
        if (json::JsonObject::TryParse(body, root) && root)
            rows = root.GetNamedObject(L"result").GetNamedArray(L"data");
    }
    if (!rows || rows.Size() > 2048)
        return {};

    StockIntraday chart;
    for (const auto& row : rows) {
        if (row.ValueType() != json::JsonValueType::Object)
            continue;
        const auto values = row.GetObject();
        const std::wstring time(values.GetNamedString(nasdaq ? L"d" : L"day", L""));
        if (time.size() < 16 || time[4] != L'-' || time[7] != L'-' || time[10] != L' ' || time[13] != L':' ||
            !ValidTimestamp(time.substr(0, 4) + time.substr(5, 2) + time.substr(8, 2) + time.substr(11, 2) + time.substr(14, 2) + L"00"))
            continue;
        const int hour = (time[11] - L'0') * 10 + time[12] - L'0';
        const int minute = (time[14] - L'0') * 10 + time[15] - L'0';
        const int marketMinute = hour * 60 + minute;
        if (marketMinute < stock::kOpenMinute || marketMinute > (nasdaq ? 960 : 900) ||
            (!nasdaq && marketMinute > stock::kMorningClose && marketMinute < stock::kAfternoonOpen))
            continue;
        double price{};
        if (!Number(WideToUtf8(values.GetNamedString(nasdaq ? L"c" : L"close", L"")), price) || price <= 0)
            continue;
        const auto date = time.substr(0, 10);
        if (date < chart.date)
            continue;
        if (date > chart.date) {
            chart.date = date;
            chart.points.clear();
        }
        auto quantity = [&](const wchar_t* key) {
            const auto text = WideToUtf8(values.GetNamedString(key, L""));
            double value{};
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, value);
            return parsed.ec == std::errc{} && parsed.ptr == end && value >= 0 && value < 1e16 ? value : -1.;
        };
        chart.points.push_back({marketMinute, price, quantity(nasdaq ? L"v" : L"volume"), quantity(L"amount")});
    }
    std::ranges::stable_sort(chart.points, {}, &StockPricePoint::minute);
    chart.points.erase(std::ranges::unique(chart.points, {}, &StockPricePoint::minute).begin(), chart.points.end());
    // Index turnover is measured in constituent shares, not index units.
    if (std::ranges::find(kStockIndices, code) == std::end(kStockIndices)) {
        double volume = 0, amount = 0;
        int previous = stock::kOpenMinute;
        for (auto& point : chart.points) {
            if (!stock::Adjacent(previous, point.minute, nasdaq) || point.volume < 0 || point.amount < 0 || (point.volume == 0) != (point.amount == 0))
                break;
            previous = point.minute;
            volume += point.volume;
            amount += point.amount;
            if (volume > 0)
                point.vwap = amount / volume;
        }
    }
    return chart;
}

}

std::vector<StockQuote> ParseStockQuotes(const std::string& bytes)
{
    std::vector<StockQuote> quotes;
    std::string_view body(bytes);
    while (!body.empty()) {
        auto end = body.find(';');
        auto row = body.substr(0, end);
        body.remove_prefix(end == body.npos ? body.size() : end + 1);
        auto start = row.find("v_");
        if (start == row.npos)
            continue;
        row.remove_prefix(start + 2);
        const auto delimiter = row.find("=\"");
        if (delimiter == row.npos || row.size() <= delimiter + 2 || row.back() != '"')
            continue;
        auto code = Decode(row.substr(0, delimiter));
        if (!IsQuoteSymbol(code))
            continue;
        row.remove_prefix(delimiter + 2);
        row.remove_suffix(1);
        std::string_view fields[33]{};
        for (auto& field : fields) {
            auto pos = row.find('~');
            field = row.substr(0, pos);
            if (pos == row.npos)
                break;
            row.remove_prefix(pos + 1);
        }
        auto name = Decode(fields[1]);
        auto time = Decode(fields[30]);
        const bool nasdaq = code == L"usIXIC";
        if (nasdaq && time.size() == 19 && time[4] == L'-' && time[7] == L'-' && time[10] == L' ' && time[13] == L':' && time[16] == L':') {
            for (size_t separator : {16u, 13u, 10u, 7u, 4u})
                time.erase(separator, 1);
        }
        if (name.empty() || Decode(fields[2]) != (nasdaq ? L".IXIC" : code.substr(2)) || !ValidTimestamp(time))
            continue;
        double price{}, change{};
        if (!Number(fields[3], price) || price < 0 || !Number(fields[32], change))
            continue;
        double previousClose{};
        if (!Number(fields[4], previousClose) || previousClose <= 0)
            previousClose = 0;
        quotes.push_back({code, name, price ? std::format(L"{:.2f}", price) : L"—",
                          !price ? L"—" : change == 0 ? L"0.00%" : std::format(L"{:+.2f}%", change), time, false, previousClose});
    }
    return quotes;
}

std::vector<StockQuote> FetchStocks(const std::vector<std::wstring>& codes)
{
    MarketConnection connection(L"qt.gtimg.cn");
    if (!connection.handle)
        return {};
    std::vector<StockQuote> result;
    for (size_t i = 0; i < codes.size();) {
        std::wstring path = L"/q=";
        const auto end = std::min(i + 100, codes.size());
        for (; i < end; ++i) {
            if (!IsQuoteSymbol(codes[i]))
                continue;
            if (path.back() != L'=')
                path += L',';
            path += codes[i];
        }
        if (path.back() == L'=')
            continue;
        const auto bytes = connection.Get(path);
        for (auto& quote : ParseStockQuotes(bytes))
            result.push_back(std::move(quote));
    }
    return result;
}

std::string FetchStockChart(const std::wstring& code)
{
    if (!IsQuoteSymbol(code))
        return {};
    const bool nasdaq = code == L"usIXIC";
    MarketConnection connection(nasdaq ? L"stock.finance.sina.com.cn" : L"quotes.sina.cn");
    if (!connection.handle)
        return {};
    const std::wstring path = nasdaq
        ? L"/usstock/api/json_v2.php/US_MinKService.getMinK?symbol=.ixic&type=1"
        : L"/cn/api/openapi.php/CN_MarketDataService.getKLineData?symbol=" + code + L"&scale=1&ma=no&datalen=500";
    return connection.Get(path);
}

StockIntraday ParseStockChart(const std::string& bytes, const std::wstring& code)
{
    try {
        return ParseSinaIntraday(bytes, code);
    } catch (const winrt::hresult_error&) {
        return {};
    }
}
}
