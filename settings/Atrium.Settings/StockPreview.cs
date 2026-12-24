using System.Globalization;
using System.Text;

namespace Atrium.Settings;

// Settings reads snapshots for validation and preview. The core owns automatic polling.
internal sealed record StockPreview(string Name, string Price, string Change, DateTime Time)
{
    private static readonly HttpClient Client = new() { Timeout = TimeSpan.FromSeconds(6), MaxResponseContentBufferSize = 1024 * 1024 };
    private static readonly Encoding Gbk = CodePagesEncodingProvider.Instance.GetEncoding(936)!;

    internal static async Task<Dictionary<string, StockPreview>> ReadAsync(string[] codes)
    {
        var quotes = new Dictionary<string, StockPreview>();
        foreach (string[] batch in codes.Chunk(100))
        {
            try
            {
                byte[] bytes = await Client.GetByteArrayAsync("https://qt.gtimg.cn/q=" + string.Join(",", batch)).ConfigureAwait(false);
                Parse(Gbk.GetString(bytes), batch, quotes);
            }
            catch (Exception ex) when (ex is HttpRequestException or TaskCanceledException)
            {
                // Missing symbols are reported by the caller. Other batches can still succeed.
            }
        }
        return quotes;
    }

    internal static void Parse(string body, string[] batch, Dictionary<string, StockPreview> quotes)
    {
        foreach (string line in body.Split(';', StringSplitOptions.TrimEntries))
        {
            int delimiter = line.IndexOf("=\"", StringComparison.Ordinal);
            if (!line.StartsWith("v_", StringComparison.Ordinal) || delimiter < 5 || line.Length <= delimiter + 2 || !line.EndsWith('"')) continue;
            string symbol = line[2..delimiter];
            if (!batch.Contains(symbol)) continue;
            bool nasdaq = symbol == "usIXIC";
            string[] fields = line[(delimiter + 2)..^1].Split('~');
            if (fields.Length < 33 || fields[2] != (nasdaq ? ".IXIC" : symbol[2..]) || fields[1].Length == 0 ||
                !Number(fields[3], out decimal price) || price < 0 || !Number(fields[32], out decimal change) ||
                !DateTime.TryParseExact(fields[30], nasdaq ? "yyyy-MM-dd HH:mm:ss" : "yyyyMMddHHmmss",
                    CultureInfo.InvariantCulture, DateTimeStyles.None, out var time))
            {
                continue;
            }
            if (quotes.TryGetValue(symbol, out var previous) && previous.Time > time) continue;
            quotes[symbol] = new StockPreview(fields[1], price > 0 ? price.ToString("F2", CultureInfo.InvariantCulture) : "—",
                price > 0 ? change.ToString("+0.00;-0.00;0.00", CultureInfo.InvariantCulture) + "%" : "—", time);
        }
    }

    private static bool Number(string field, out decimal value) =>
        decimal.TryParse(field, NumberStyles.Float, CultureInfo.InvariantCulture, out value) && Math.Abs(value) < 100_000_000;
}
