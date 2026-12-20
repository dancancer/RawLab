using System.Text.RegularExpressions;

internal static class StaticKeyChecks
{
    private static readonly Regex Call = new(@"\bLoc\.(?:Text|Format)\(");
    private static readonly Regex Builder = new(@"\b[Ss]tring\.(?:Concat|Format|Join)\(");

    internal sealed record KeyArgument(string Location, string Text);

    internal static string SourceDirectory()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory != null; directory = directory.Parent)
            if (File.Exists(Path.Combine(directory.FullName, "RawLabWindows.csproj"))) return directory.FullName;
        throw new DirectoryNotFoundException("Cannot locate RawLabWindows.csproj above " + AppContext.BaseDirectory);
    }

    internal static IEnumerable<KeyArgument> Arguments(string directory) =>
        Directory.GetFiles(directory, "*.cs", SearchOption.AllDirectories)
        .Where(file => !Path.GetRelativePath(directory, file).Split(Path.DirectorySeparatorChar)
            .Any(part => part is "tests" or "bin" or "obj"))
        .Order(StringComparer.Ordinal).SelectMany(file =>
        {
            var source = File.ReadAllText(file);
            return Call.Matches(source).Select(call => new KeyArgument(
                $"{Path.GetRelativePath(directory, file)}:{Line(source, call.Index)}",
                FirstArgument(source, call.Index + call.Length)));
        });

    internal static bool IsComposed(string argument)
    {
        if (Builder.IsMatch(argument)) return true;
        var brackets = 0;
        for (var i = 0; i < argument.Length; i++)
        {
            var c = argument[i];
            if (c == '$' && i + 1 < argument.Length && argument[i + 1] is '"' or '@') return true;
            if (c is '"' or '\'') { i = SkipLiteral(argument, i); continue; }
            brackets += c == '[' ? 1 : c == ']' ? -1 : 0;
            if (c == '+' && brackets == 0) return true;
        }
        return false;
    }

    internal static IEnumerable<string> Literals(string argument)
    {
        for (var i = 0; i < argument.Length; i++)
        {
            if (argument[i] is not ('"' or '\'')) continue;
            var end = SkipLiteral(argument, i);
            if (argument[i] == '"')
            {
                var content = argument[(i + 1)..end];
                yield return IsVerbatimString(argument, i)
                    ? content.Replace("\"\"", "\"")
                    : Regex.Unescape(content);
            }
            i = end;
        }
    }

    private static string FirstArgument(string source, int start)
    {
        var depth = 0;
        var i = start;
        for (; i < source.Length; i++)
        {
            var c = source[i];
            if (c is '"' or '\'') { i = SkipLiteral(source, i); continue; }
            if (c is '(' or '[' or '{') depth++;
            else if (c is ')' or ']' or '}') { if (depth == 0) break; depth--; }
            else if (c == ',' && depth == 0) break;
        }
        return source[start..i].Trim();
    }

    private static bool IsVerbatimString(string text, int quoteIndex) =>
        text[quoteIndex] == '"' &&
        ((quoteIndex > 0 && text[quoteIndex - 1] == '@') ||
         (quoteIndex > 1 && text[quoteIndex - 2] == '@' && text[quoteIndex - 1] == '$'));

    private static int SkipLiteral(string text, int start)
    {
        var quote = text[start];
        var i = start + 1;
        if (IsVerbatimString(text, start))
        {
            for (; i < text.Length; i++)
            {
                if (text[i] != '"') continue;
                if (i + 1 < text.Length && text[i + 1] == '"') { i++; continue; }
                return i;
            }
            return text.Length;
        }
        for (; i < text.Length && text[i] != quote; i++)
            if (text[i] == '\\') i++;
        return i;
    }

    private static int Line(string source, int index) => source.AsSpan(0, index).Count('\n') + 1;
}
