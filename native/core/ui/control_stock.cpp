#include "ui/control_center.h"

#include "design_tokens.h"
#include "localization.h"
#include "ui/control_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <format>

namespace atrium {
namespace {
using control::kPad;

constexpr float kStockHeaderHeight = 37.f;
constexpr float kChartHeight = 149.f;
constexpr float kSummaryHeight = 78.f;
constexpr float kTimeAxisHeight = 23.f;
constexpr float kVolumeHeight = 54.f;
constexpr float kFooterHeight = 28.f;
constexpr UINT kChartRefreshMs = 60'000;
constexpr UINT kChartPollMs = 125;
using stock::kOpenMinute;
using stock::kMorningClose;
using stock::kAfternoonOpen;
// Keep the last morning bar and the first afternoon bar in distinct columns.
constexpr int kLunchGap = kAfternoonOpen - kMorningClose - 1;
constexpr float kTextClearance = 2.f; // Account for glyph overhang and pixel rounding.

std::wstring StockNumber(std::wstring text)
{
    const auto language = LanguageTag();
    const wchar_t grouping = language == L"tr" ? L'.' : language == L"ru" ? L'\u00a0' : L',';
    const auto decimal = text.find(L'.');
    if (decimal != text.npos && (language == L"ru" || language == L"tr"))
        text[decimal] = L',';
    const int digits = int(decimal == text.npos ? text.size() : decimal);
    const int sign = text.starts_with(L'+') || text.starts_with(L'-') ? 1 : 0;
    for (int i = digits - 3; i > sign; i -= 3)
        text.insert(size_t(i), 1, grouping);
    return text;
}

std::wstring StockAmount(double value)
{
    return StockNumber(std::abs(value) < .005 ? L"0.00" : std::format(L"{:+.2f}", value));
}

void PaintStockQuote(Canvas& c, D2D1_RECT_F row, const std::wstring& rawPrice, const std::wstring& delta,
                     const std::wstring& rawPercent, D2D1_COLOR_F color)
{
    constexpr auto weight = DWRITE_FONT_WEIGHT_BOLD;
    constexpr float priceSize = 32.f, changeSize = 16.f;
    constexpr float groupGap = 18.f, itemGap = 10.f;
    const auto price = StockNumber(rawPrice);
    const auto percent = StockNumber(rawPercent);
    const float width = row.right - row.left;
    const float priceWidth = c.TextWidth(price, priceSize, weight) + kTextClearance;
    const float percentWidth = c.TextWidth(percent, changeSize, weight) + kTextClearance;
    const float deltaWidth = delta.empty() ? 0.f : c.TextWidth(delta, changeSize, weight) + kTextClearance;
    const float changesWidth = deltaWidth + groupGap + percentWidth;
    const bool stacked = priceWidth + (delta.empty() ? 0.f : itemGap) + changesWidth > width;
    const float mainSize = stacked ? std::min(design::kTypeLargeTitle, priceSize * width / priceWidth) : priceSize;
    const float scale = std::min(1.f, width / changesWidth);
    const float deltaLeft = stacked ? row.left : row.left + priceWidth + itemGap;
    const float changeY = stacked ? row.bottom - 9 : (row.top + row.bottom) / 2 + 1;
    // Give comma descenders room beyond the line box in the compact two-row layout.
    const float priceY = stacked ? row.top + 13 : (row.top + row.bottom) / 2;
    c.Text(price, D2D1::RectF(row.left, priceY - 22, row.right, priceY + 22),
           mainSize, color, weight);
    if (!delta.empty())
        c.Text(delta, D2D1::RectF(deltaLeft, changeY - 11, row.right - percentWidth * scale, changeY + 11),
               changeSize * scale, color, weight);
    c.Text(percent, D2D1::RectF(row.left, changeY - 11, row.right, changeY + 11), changeSize * scale, color, weight, 2);
}

std::wstring StockClock(int minute)
{
    return std::format(L"{:02}:{:02}", minute / 60, minute % 60);
}

std::wstring StockDate(const std::wstring& date)
{
    if (date.size() != 10 || LanguageTag() != L"zh-Hans")
        return date;
    const auto month = date.substr(date[5] == L'0' ? 6 : 5, date[5] == L'0' ? 1 : 2);
    const auto day = date.substr(date[8] == L'0' ? 9 : 8);
    return month + L"月" + day + L"日";
}
}

void ControlCenter::OpenStock(RECT anchor, RECT bar, const StockQuote& quote)
{
    stockQuote_ = quote;
    stockCursor_ = {-1, -1};
    stockIntraday_ = {};
    stockChartLoading_ = true;
    Open(anchor, bar, Panel::Stock);
    PollStockChart();
}

void ControlCenter::UpdateStock(const StockQuote& quote)
{
    if (stockQuote_ != quote) {
        stockQuote_ = quote;
        surface_.Invalidate();
    }
}

void ControlCenter::PollStockChart()
{
    if (!surface_.Visible() || page_ != Page::Stock)
        return;

    if (stockChartRequest_.valid()) {
        if (stockChartRequest_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            SetTimer(surface_.Hwnd(), kStockChartTimer, kChartPollMs, nullptr);
            return;
        }
        auto bytes = stockChartRequest_.get();
        if (stockChartSymbol_ == stockQuote_.code) {
            stockIntraday_ = ParseStockChart(bytes, stockChartSymbol_);
            stockChartLoading_ = false;
            surface_.Invalidate();
            SetTimer(surface_.Hwnd(), kStockChartTimer, kChartRefreshMs, nullptr);
            return;
        }
    }

    stockChartSymbol_ = stockQuote_.code;
    stockChartRequest_ = std::async(std::launch::async, FetchStockChart, stockChartSymbol_);
    SetTimer(surface_.Hwnd(), kStockChartTimer, kChartPollMs, nullptr);
}

float ControlCenter::StockHeight() const
{
    return kStockHeaderHeight + kSummaryHeight + kChartHeight + kVolumeHeight + kTimeAxisHeight + kFooterHeight + kPad;
}

void ControlCenter::PaintStock(Canvas& c, const Theme& t, D2D1_RECT_F card)
{
    const auto& quote = stockQuote_;
    const auto code = quote.code.size() > 2 ? quote.code.substr(2) : quote.code;
    const auto indexLabel = stock::IndexLabel(quote.code);
    const std::wstring title = indexLabel ? Tr(indexLabel) : quote.name;
    constexpr float font = design::kTypeFootnote;
    constexpr float label = design::kTypeCaption;
    constexpr float inset = 19.f;
    const float right = card.right - inset;
    const float summary = card.top + kStockHeaderHeight;
    const auto rise = D2D1::ColorF(t.light ? 0xc43a42 : 0xff7777);
    const auto fall = D2D1::ColorF(t.light ? 0x00835e : 0x49d9a8);
    const auto priceLine = D2D1::ColorF(t.light ? 0x216cf0 : 0x61acff);
    const auto average = D2D1::ColorF(t.light ? 0xa25e00 : 0xffbe65);
    const auto grid = D2D1::ColorF(t.light ? 0xe4eaf1 : 0x344258);
    auto ink = [&](double delta) -> D2D1_COLOR_F { return delta > 0 ? rise : delta < 0 ? fall : t.subtext; };
    auto quoteInk = [&](const std::wstring& percent) {
        return ink(percent.starts_with(L"+") ? 1 : percent.starts_with(L"-") ? -1 : 0);
    };
    const float top = summary + kSummaryHeight;
    const float bottom = top + kChartHeight;

    c.Fill(card, radius_, D2D1::ColorF(t.light ? 0xffffff : 0x171f2b));
    const auto& points = stockIntraday_.points;
    const float header = card.top + 12;
    const auto& name = title.empty() ? code : title;
    const auto stampDate = points.empty() ? L"" : StockDate(stockIntraday_.date);
    const float timestampWidth = points.empty() ? 0.f : c.TextWidth(stampDate + L"   00:00", label) + 10.f;
    const float metadataLeft = right - timestampWidth;
    const float codeWidth = title.empty() ? 0.f : c.TextWidth(code, label) + kTextClearance;
    const float nameEnd = std::min(metadataLeft - codeWidth - 8,
                                   inset + c.TextWidth(name, design::kTypeHeadline, DWRITE_FONT_WEIGHT_SEMI_BOLD) + kTextClearance);
    c.Text(name, D2D1::RectF(inset, header, nameEnd, header + 23),
           design::kTypeHeadline, t.text, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    if (!title.empty())
        c.Text(code, D2D1::RectF(nameEnd + 6, header + 1, metadataLeft, header + 24), label, t.subtext);
    const auto row = D2D1::RectF(inset, summary, right, summary + 46);
    if (points.empty()) {
        const auto change = quote.previousClose > 0 && !quote.price.empty() && quote.price != L"—" ?
            StockAmount(std::wcstod(quote.price.c_str(), nullptr) - quote.previousClose) : L"";
        PaintStockQuote(c, row, quote.price, change, quote.percent, quoteInk(quote.percent));
        c.Text(stockChartLoading_ ? Tr(L"Loading chart…") : Tr(L"Chart data unavailable"),
               D2D1::RectF(inset, top, right, bottom), design::kTypeBody, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 1);
        return;
    }

    const bool nasdaq = quote.code == L"usIXIC";
    const float volumeTop = bottom + 12, base = bottom + kVolumeHeight;
    auto elapsed = [nasdaq](int minute) {
        return minute - kOpenMinute - (!nasdaq && minute >= kAfternoonOpen ? kLunchGap : 0);
    };
    auto date = stockIntraday_.date;
    std::erase(date, L'-');
    const bool sameDate = !date.empty() && quote.time.starts_with(date);
    const double reference = sameDate ? quote.previousClose : 0;
    double low = points.front().price, high = low, maxVolume = 0;
    const bool index = indexLabel != nullptr;
    // Index levels have no traded units. Use the running mean of minute closes.
    std::vector<double> averages;
    averages.reserve(points.size());
    double sum = 0, totalVolume = 0;
    for (const auto& point : points) {
        sum += point.price;
        averages.push_back(index ? sum / (averages.size() + 1) : point.vwap);
        totalVolume += std::max(0., point.volume);
        low = std::min(low, point.price);
        high = std::max(high, point.price);
        if (averages.back() > 0) {
            low = std::min(low, averages.back());
            high = std::max(high, averages.back());
        }
        maxVolume = std::max(maxVolume, point.volume);
    }
    // Use yesterday's close as a grid line and devote more space to the side with the larger move.
    const double anchor = reference > 0 ? reference : (high + low) / 2;
    const double down = std::max(0., anchor - low), up = std::max(0., high - anchor);
    int below = 2;
    if (down > 0 && up > 0)
        below = std::clamp(int(std::lround(4 * down / (down + up))), 1, 3);
    else if (down > 0)
        below = 4;
    else if (up > 0)
        below = 0;
    const double rawTick = std::max({.01, anchor * .00025, 1.06 * down / std::max(1, below), 1.06 * up / std::max(1, 4 - below)});
    const double unit = std::max(.01, std::pow(10., std::floor(std::log10(rawTick)) - 1));
    const double tick = std::ceil(rawTick / unit) * unit;
    const double ceiling = anchor + (4 - below) * tick;
    auto yAt = [&](double price) { return top + kChartHeight * float((ceiling - price) / (4 * tick)); };
    constexpr auto axisWeight = DWRITE_FONT_WEIGHT_MEDIUM;
    constexpr float axisGap = 7.f;
    std::array<std::wstring, 5> prices, percentages;
    float priceWidth = 0.f, percentWidth = 0.f;
    for (size_t i = 0; i < prices.size(); ++i) {
        const double level = anchor + (int(i) - below) * tick;
        prices[i] = StockNumber(std::format(L"{:.2f}", level));
        priceWidth = std::max(priceWidth, c.TextWidth(prices[i], label, axisWeight));
        if (reference > 0) {
            percentages[i] = StockAmount((level / reference - 1) * 100) + L"%";
            percentWidth = std::max(percentWidth, c.TextWidth(percentages[i], label, axisWeight));
        }
    }
    const float left = inset + std::max(28.f, priceWidth + kTextClearance) + axisGap;
    const float end = right - std::max(28.f, percentWidth + kTextClearance) - axisGap;
    const float plotStart = left + 3, plotEnd = end - 10;
    const int latest = elapsed(points.back().minute);
    const float step = (plotEnd - plotStart) / float(std::max(4, latest));
    auto xAt = [&](int minute) { return plotStart + elapsed(minute) * step; };

    const auto& cursor = stockCursor_;
    const bool inspecting = cursor.x >= left && cursor.x <= std::min(end, xAt(points.back().minute) + 3)
        && cursor.y >= top && cursor.y <= base;
    const auto& selected = inspecting ? *std::ranges::min_element(points, {}, [&](const auto& point) {
        return std::abs(xAt(point.minute) - cursor.x);
    }) : points.back();
    const auto timestamp = stampDate + L"   " + StockClock(selected.minute);
    c.Text(timestamp, D2D1::RectF(metadataLeft, header + 1, right, header + 24), label, t.subtext,
           DWRITE_FONT_WEIGHT_NORMAL, 2);
    const bool useQuote = !inspecting && !quote.stale && sameDate && !quote.price.empty() && quote.price != L"—";
    const auto price = useQuote ? quote.price : std::format(L"{:.2f}", selected.price);
    const double shownPrice = useQuote ? std::wcstod(price.c_str(), nullptr) : selected.price;
    const double delta = shownPrice - reference;
    const double changePercent = reference > 0 ? delta / reference * 100 : 0;
    const auto percent = useQuote ? quote.percent : reference <= 0 ? L"—" :
        std::abs(changePercent) < .005 ? L"0.00%" : std::format(L"{:+.2f}%", changePercent);
    const auto change = reference > 0 ? StockAmount(delta) : L"";
    PaintStockQuote(c, row, price, change, percent, quoteInk(percent));

    const double selectedAverage = averages[&selected - points.data()];

    auto shade = priceLine;
    shade.a = .18f;
    auto transparent = shade;
    transparent.a = 0;
    std::vector<D2D1_POINT_2F> area;
    for (size_t first = 0; first < points.size();) {
        size_t next = first + 1;
        while (next < points.size() && stock::Adjacent(points[next - 1].minute, points[next].minute, nasdaq))
            ++next;
        if (next - first > 1) {
            area.clear();
            for (size_t i = first; i < next; ++i)
                area.push_back(D2D1::Point2F(xAt(points[i].minute), yAt(points[i].price)));
            area.push_back(D2D1::Point2F(area.back().x, bottom));
            area.push_back(D2D1::Point2F(area.front().x, bottom));
            c.Polygon(area, shade, 0, transparent);
        }
        first = next;
    }

    const int tickMinutes = latest >= 30 ? int(std::lround(latest / 15.)) * 5 : std::max(1, latest / 3);
    auto drawTimeTick = [&](int minute) {
        const float x = xAt(minute);
        c.Line(x, top, x, base, grid);
        c.Text(StockClock(minute), D2D1::RectF(x - 25, base + 2, x + 25, base + kTimeAxisHeight),
               label, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 1);
    };
    drawTimeTick(kOpenMinute);
    if (!nasdaq && points.back().minute >= kAfternoonOpen) {
        constexpr auto lunch = L"11:30 / 13:00";
        const float halfLunch = (c.TextWidth(lunch, label) + kTextClearance) / 2;
        const float halfTime = (c.TextWidth(L"00:00", label) + kTextClearance) / 2;
        const float lunchX = xAt(kMorningClose);
        const float center = std::min(lunchX, right - halfLunch);
        c.Line(lunchX, top, lunchX, base, grid);
        const float clearance = halfLunch + halfTime + 6;
        c.Text(lunch, D2D1::RectF(center - halfLunch, base + 2, center + halfLunch, base + kTimeAxisHeight),
               label, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 1);
        constexpr int midMorning = (kOpenMinute + kMorningClose) / 2;
        if (center - xAt(midMorning) >= clearance)
            drawTimeTick(midMorning);
        // The header still shows the latest time just after trading resumes.
        if (plotEnd - center >= clearance)
            drawTimeTick(points.back().minute);
    } else {
        if (latest >= 6)
            for (int offset : {tickMinutes, 2 * tickMinutes})
                if (latest - offset >= tickMinutes / 2)
                    drawTimeTick(kOpenMinute + offset);
        if (latest > 0)
            drawTimeTick(points.back().minute);
    }

    // Align the continuous price guides to device pixels above the gradient.
    const float scale = surface_.Scale();
    const auto guide = D2D1::ColorF(t.light ? 0xd9e2ec : 0x405069);
    for (int i = 0; i <= 4; ++i) {
        const double level = anchor + (i - below) * tick;
        const float y = yAt(level);
        const bool zero = i == below && reference > 0;
        const float pixels = std::max(1.f, std::round(scale * (zero ? 1.4f : .85f)));
        const float lineY = (std::round(y * scale - pixels / 2) + pixels / 2) / scale;
        c.Line(left, lineY, end, lineY, zero ? t.faint : guide, pixels / scale);
        c.Text(prices[i], D2D1::RectF(inset, y - 9, left - axisGap, y + 9), label, t.subtext, axisWeight, 2);
        if (!percentages[i].empty()) {
            c.Text(percentages[i], D2D1::RectF(end + axisGap, y - 9, right, y + 9), label, ink(i - below), axisWeight);
        }
    }

    // Preserve the full spike and keep ordinary bars visible on outlier days.
    const bool rootScale = maxVolume * points.size() > 10 * totalVolume;
    const std::wstring volumeLabelText = Tr(L"Vol.");
    const float volumeLabelWidth = c.TextWidth(volumeLabelText, label, axisWeight) + kTextClearance;
    const float volumeFont = label * std::min(1.f, (left - axisGap - inset) / volumeLabelWidth);
    c.Text(volumeLabelText, D2D1::RectF(inset, volumeTop, left - axisGap, base), volumeFont, t.subtext, axisWeight, 2);
    c.Line(left, base, end, base, grid);
    for (size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        const float x = xAt(point.minute), y = yAt(point.price);
        const auto& prev = points[i ? i - 1 : 0];
        const float previousX = xAt(prev.minute);
        if (i && stock::Adjacent(prev.minute, point.minute, nasdaq)) {
            if (averages[i - 1] > 0 && averages[i] > 0)
                c.Line(previousX, yAt(averages[i - 1]), x, yAt(averages[i]), average, 1.2f);
            c.Line(previousX, yAt(prev.price), x, y, priceLine, 1.5f);
        } else {
            c.Circle(x, y, 1, priceLine);
        }
        if (point.volume > 0) {
            const float ratio = float(point.volume / maxVolume);
            const float height = std::max(1.f, (base - volumeTop) * (rootScale ? std::sqrt(ratio) : ratio));
            const double prior = i ? prev.price : reference > 0 ? reference : point.price;
            const auto color = point.price > prior ? D2D1::ColorF(t.light ? 0xf16b70 : 0xff7777) : ink(point.price - prior);
            c.Line(x, base, x, base - height, color, std::clamp(step * .8f, .5f, 5.f));
        }
    }

    const float x = xAt(selected.minute), y = yAt(selected.price);
    if (inspecting) {
        c.Line(x, top, x, base, t.subtext);
        c.Line(left, y, end, y, t.subtext);
    }
    c.Circle(x, y, 6, shade);
    c.Circle(x, y, 3.4f, priceLine);
    const float separator = base + kTimeAxisHeight;
    c.Line(inset, separator, right, separator, D2D1::ColorF(t.light ? 0xcbd5e1 : 0x52627a), 1.2f);
    const auto footer = D2D1::RectF(inset, separator + 5, right, separator + kFooterHeight);
    const auto volume = selected.volume >= 0 ? StockNumber(std::format(L"{:.0f}", selected.volume)) : L"—";
    const std::wstring volumeLabel = Tr(L"1 min vol.");
    c.Text(volumeLabel, footer, font, t.subtext);
    c.Text(volume, D2D1::RectF(footer.left + c.TextWidth(volumeLabel, font) + 9, footer.top, footer.right, footer.bottom),
           font, t.text, DWRITE_FONT_WEIGHT_BOLD);
    if (selectedAverage > 0) {
        const double fromAverage = shownPrice - selectedAverage;
        const auto amount = StockAmount(fromAverage);
        const float amountLeft = right - c.TextWidth(amount, font, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        c.Text(Tr(index ? L"vs. mean" : L"vs. VWAP"), D2D1::RectF(footer.left, footer.top, amountLeft - 9, footer.bottom),
               font, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 2);
        c.Text(amount, footer, font, ink(fromAverage), DWRITE_FONT_WEIGHT_SEMI_BOLD, 2);
    }
}
}
