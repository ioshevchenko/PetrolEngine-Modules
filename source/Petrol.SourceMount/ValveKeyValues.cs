using System.Text;

namespace Petrol.SourceMount;

public enum ValveTokenKind
{
    String,
    OpenBrace,
    CloseBrace,
    End,
}

public readonly record struct ValveToken(ValveTokenKind Kind, string Text);

// Tokenizer for Valve KeyValues text (VMT/VMF/entity lumps). Handles quoted and unquoted
// strings, braces, and // line comments.
public sealed class ValveTokenizer
{
    private readonly string _text;
    private int _pos;

    public ValveTokenizer(string text)
    {
        _text = text ?? string.Empty;
    }

    public ValveToken Next()
    {
        SkipTrivia();
        if (_pos >= _text.Length)
            return new ValveToken(ValveTokenKind.End, string.Empty);

        var ch = _text[_pos];
        if (ch == '{')
        {
            _pos++;
            return new ValveToken(ValveTokenKind.OpenBrace, "{");
        }
        if (ch == '}')
        {
            _pos++;
            return new ValveToken(ValveTokenKind.CloseBrace, "}");
        }
        if (ch == '"')
        {
            _pos++;
            var builder = new StringBuilder();
            while (_pos < _text.Length)
            {
                var c = _text[_pos++];
                if (c == '"') return new ValveToken(ValveTokenKind.String, builder.ToString());
                if (c == '\\' && _pos < _text.Length)
                {
                    var next = _text[_pos];
                    if (next == '"' || next == '\\')
                    {
                        builder.Append(next);
                        _pos++;
                        continue;
                    }
                }
                builder.Append(c);
            }
            return new ValveToken(ValveTokenKind.String, builder.ToString());
        }

        var start = _pos;
        while (_pos < _text.Length)
        {
            var c = _text[_pos];
            if (char.IsWhiteSpace(c) || c == '{' || c == '}' || c == '"') break;
            if (c == '/' && _pos + 1 < _text.Length && _text[_pos + 1] == '/') break;
            _pos++;
        }
        return new ValveToken(ValveTokenKind.String, _text[start.._pos]);
    }

    private void SkipTrivia()
    {
        while (_pos < _text.Length)
        {
            var ch = _text[_pos];
            if (char.IsWhiteSpace(ch))
            {
                _pos++;
                continue;
            }
            if (ch == '/' && _pos + 1 < _text.Length && _text[_pos + 1] == '/')
            {
                _pos += 2;
                while (_pos < _text.Length && _text[_pos] != '\n') _pos++;
                continue;
            }
            if (ch == '/' && _pos + 1 < _text.Length && _text[_pos + 1] == '*')
            {
                _pos += 2;
                while (_pos + 1 < _text.Length && !(_text[_pos] == '*' && _text[_pos + 1] == '/')) _pos++;
                _pos = Math.Min(_text.Length, _pos + 2);
                continue;
            }
            break;
        }
    }
}

public sealed class ValveKeyValues
{
    public string Name { get; set; } = string.Empty;
    public Dictionary<string, string> Values { get; } = new(StringComparer.OrdinalIgnoreCase);
    public List<ValveKeyValues> Blocks { get; } = new();

    public string? Get(string key) => Values.TryGetValue(key, out var value) ? value : null;

    public ValveKeyValues? GetBlock(string name)
    {
        foreach (var block in Blocks)
            if (name.Equals(block.Name, StringComparison.OrdinalIgnoreCase))
                return block;
        return null;
    }
}

public static class ValveKeyValuesParser
{
    // Parses a VMT-style document: one root key followed by a `{ ... }` block.
    public static ValveKeyValues Parse(string text)
    {
        var tokenizer = new ValveTokenizer(text);
        var token = tokenizer.Next();
        while (token.Kind == ValveTokenKind.String && token.Text.Length == 0)
            token = tokenizer.Next();
        if (token.Kind != ValveTokenKind.String)
            throw new FormatException("KeyValues document has no root key.");

        var rootName = token.Text;
        var next = tokenizer.Next();
        if (next.Kind != ValveTokenKind.OpenBrace)
            throw new FormatException($"KeyValues root '{rootName}' is missing '{{'.");
        var root = ParseBlockBody(tokenizer, rootName);
        return root;
    }

    public static ValveKeyValues ParseBlockBody(ValveTokenizer tokenizer, string name)
    {
        var node = new ValveKeyValues { Name = name };
        while (true)
        {
            var keyToken = tokenizer.Next();
            if (keyToken.Kind == ValveTokenKind.CloseBrace)
                return node;
            if (keyToken.Kind == ValveTokenKind.End)
                throw new FormatException($"Unexpected end of KeyValues block '{name}'.");
            if (keyToken.Kind != ValveTokenKind.String)
                throw new FormatException("Expected a KeyValues key.");

            var valueToken = tokenizer.Next();
            if (valueToken.Kind == ValveTokenKind.OpenBrace)
            {
                node.Blocks.Add(ParseBlockBody(tokenizer, keyToken.Text));
            }
            else if (valueToken.Kind == ValveTokenKind.String)
            {
                node.Values[keyToken.Text] = valueToken.Text;
            }
            else
            {
                throw new FormatException(
                    $"KeyValues key '{keyToken.Text}' in block '{name}' has no value.");
            }
        }
    }
}
