using System;
using System.Collections.Generic;
using System.Text.Json;

namespace KugouTimeline
{
    internal static class JsonHelper
    {
        public static object Parse(string text)
        {
            if (string.IsNullOrEmpty(text)) return null;
            using (JsonDocument doc = JsonDocument.Parse(text))
            {
                return FromElement(doc.RootElement);
            }
        }

        private static object FromElement(JsonElement element)
        {
            switch (element.ValueKind)
            {
                case JsonValueKind.Object:
                {
                    var dict = new Dictionary<string, object>();
                    foreach (JsonProperty property in element.EnumerateObject())
                        dict[property.Name] = FromElement(property.Value);
                    return dict;
                }
                case JsonValueKind.Array:
                {
                    var list = new List<object>();
                    foreach (JsonElement item in element.EnumerateArray())
                        list.Add(FromElement(item));
                    return list.ToArray();
                }
                case JsonValueKind.String:
                    return element.GetString();
                case JsonValueKind.Number:
                {
                    double number;
                    if (element.TryGetDouble(out number)) return number;
                    return 0.0;
                }
                case JsonValueKind.True:
                    return true;
                case JsonValueKind.False:
                    return false;
                default:
                    return null;
            }
        }

        public static string Serialize(object value)
        {
            try
            {
                return JsonSerializer.Serialize(value);
            }
            catch (Exception)
            {
                return "";
            }
        }
    }
}
