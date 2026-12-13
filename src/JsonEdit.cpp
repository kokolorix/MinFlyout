/**
 * \file JsonEdit.cpp
 * \ingroup config
 * \brief Implementation of the in-place JSONC edits.
 */
#include "JsonEdit.h"

#include <cmath>
#include <cstdio>
#include <cwchar>

#include "Json.h"

namespace mfly::json {
namespace {

/// One member of an object, as positions in the text.
struct Member {
    std::wstring key;       ///< Key, escapes not decoded (keys here are plain).
    size_t keyStart = 0;    ///< Position of the opening quote of the key.
    size_t valueStart = 0;  ///< First character of the value.
    size_t valueEnd = 0;    ///< One past the last character of the value.
    size_t commaPos = std::wstring::npos;  ///< The comma after the value, if any.
};

/// An object, as positions in the text.
struct ObjectInfo {
    size_t open = 0;               ///< Position of \c '{'.
    size_t close = 0;              ///< Position of \c '}'.
    std::vector<Member> members;   ///< In file order.
};

/**
 * \brief Walks a JSONC text that is already known to parse.
 *
 * Because \ref SetValue runs the real parser first, the scanner only has to
 * find boundaries, not report errors; it still stops safely at the end of the
 * text if something unexpected shows up.
 */
class Scanner {
public:
    explicit Scanner(const std::wstring& text) : s_(text) {}

    /// Skips whitespace and both kinds of comments.
    void SkipTrivia(size_t& i) const {
        while (i < s_.size()) {
            const wchar_t c = s_[i];
            if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
                ++i;
            } else if (c == L'/' && i + 1 < s_.size() && s_[i + 1] == L'/') {
                while (i < s_.size() && s_[i] != L'\n') ++i;
            } else if (c == L'/' && i + 1 < s_.size() && s_[i + 1] == L'*') {
                i += 2;
                while (i + 1 < s_.size() && !(s_[i] == L'*' && s_[i + 1] == L'/')) ++i;
                i = (i + 1 < s_.size()) ? i + 2 : s_.size();
            } else {
                return;
            }
        }
    }

    /// Skips a string literal starting at \p i (which points at the quote).
    void SkipString(size_t& i) const {
        ++i;
        while (i < s_.size() && s_[i] != L'"') {
            if (s_[i] == L'\\') ++i;
            ++i;
        }
        if (i < s_.size()) ++i;
    }

    /// Skips one value of any kind starting at \p i.
    void SkipValue(size_t& i) const {
        if (i >= s_.size()) return;
        const wchar_t c = s_[i];
        if (c == L'"') {
            SkipString(i);
        } else if (c == L'{' || c == L'[') {
            int depth = 0;
            while (i < s_.size()) {
                const wchar_t d = s_[i];
                if (d == L'"') {
                    SkipString(i);
                    continue;
                }
                if (d == L'/' && i + 1 < s_.size() && (s_[i + 1] == L'/' || s_[i + 1] == L'*')) {
                    SkipTrivia(i);
                    continue;
                }
                if (d == L'{' || d == L'[') ++depth;
                if (d == L'}' || d == L']') {
                    --depth;
                    if (depth == 0) {
                        ++i;
                        return;
                    }
                }
                ++i;
            }
        } else {
            // true, false, null or a number.
            while (i < s_.size()) {
                const wchar_t d = s_[i];
                if (d == L',' || d == L'}' || d == L']' || d == L' ' || d == L'\t' ||
                    d == L'\r' || d == L'\n' || d == L'/') {
                    break;
                }
                ++i;
            }
        }
    }

    /**
     * \brief Collects the members of the object that opens at \p open.
     * \return \c false if \p open is not an object.
     */
    bool ReadObject(size_t open, ObjectInfo& out) const {
        if (open >= s_.size() || s_[open] != L'{') return false;
        out = ObjectInfo{};
        out.open = open;

        size_t i = open + 1;
        for (;;) {
            SkipTrivia(i);
            if (i >= s_.size()) return false;
            if (s_[i] == L'}') {
                out.close = i;
                return true;
            }
            if (s_[i] != L'"') return false;

            Member m;
            m.keyStart = i;
            size_t keyEnd = i;
            SkipString(keyEnd);
            m.key = s_.substr(i + 1, keyEnd - i - 2);
            i = keyEnd;

            SkipTrivia(i);
            if (i >= s_.size() || s_[i] != L':') return false;
            ++i;
            SkipTrivia(i);
            m.valueStart = i;
            SkipValue(i);
            m.valueEnd = i;

            SkipTrivia(i);
            if (i < s_.size() && s_[i] == L',') {
                m.commaPos = i;
                ++i;
            }
            out.members.push_back(std::move(m));
        }
    }

private:
    const std::wstring& s_;  ///< The text being walked.
};

/// \return Position of the first character of the line holding \p pos.
size_t LineStart(const std::wstring& s, size_t pos) {
    while (pos > 0 && s[pos - 1] != L'\n') --pos;
    return pos;
}

/// \return The run of spaces and tabs at the start of the line holding \p pos.
std::wstring IndentOf(const std::wstring& s, size_t pos) {
    const size_t start = LineStart(s, pos);
    size_t end = start;
    while (end < s.size() && (s[end] == L' ' || s[end] == L'\t')) ++end;
    return s.substr(start, end - start);
}

/// \return \c true if a line break lies in <code>[from, to)</code>.
bool HasNewline(const std::wstring& s, size_t from, size_t to) {
    for (size_t i = from; i < to && i < s.size(); ++i) {
        if (s[i] == L'\n') return true;
    }
    return false;
}

/**
 * \brief Where a new member goes after \p pos.
 *
 * If the rest of the line is empty or a line comment, the member goes to the
 * end of that line, so a comment after the last member stays with it.
 * Otherwise it goes right at \p pos.
 */
size_t EndOfLineIfOnlyComment(const std::wstring& s, size_t pos) {
    size_t i = pos;
    while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
    if (i < s.size() && s[i] == L'/' && i + 1 < s.size() && s[i + 1] == L'/') {
        while (i < s.size() && s[i] != L'\n') ++i;
    }
    if (i >= s.size()) return i;
    if (s[i] == L'\n') return (i > pos && s[i - 1] == L'\r') ? i - 1 : i;
    if (s[i] == L'\r') return i;
    return pos;
}

/// \return The line break the text already uses.
std::wstring NewlineOf(const std::wstring& s) {
    const size_t lf = s.find(L'\n');
    return (lf != std::wstring::npos && lf > 0 && s[lf - 1] == L'\r') ? L"\r\n" : L"\n";
}

/**
 * \brief Appends \p member (\c "key": value) to the object \p info.
 */
void InsertMember(std::wstring& s, const ObjectInfo& info, const std::wstring& member) {
    const std::wstring nl = NewlineOf(s);

    if (info.members.empty()) {
        if (!HasNewline(s, info.open, info.close)) {
            // {} or { } - stays on one line.
            s.replace(info.open, info.close - info.open + 1, L"{ " + member + L" }");
            return;
        }
        const std::wstring inner = IndentOf(s, info.open) + L"  ";
        s.insert(LineStart(s, info.close), inner + member + nl);
        return;
    }

    const Member& last = info.members.back();
    const bool inlineObject = !HasNewline(s, last.valueEnd, info.close);

    if (inlineObject) {
        // { "left": 0, "top": 0 } - append on the same line.
        if (last.commaPos != std::wstring::npos) {
            s.insert(last.commaPos + 1, L" " + member + L",");
        } else {
            s.insert(last.valueEnd, L", " + member);
        }
        return;
    }

    const std::wstring indent = IndentOf(s, last.keyStart);
    if (last.commaPos != std::wstring::npos) {
        // The file uses trailing commas; the new member gets one, too.
        const size_t at = EndOfLineIfOnlyComment(s, last.commaPos + 1);
        s.insert(at, nl + indent + member + L",");
    } else {
        const size_t at = EndOfLineIfOnlyComment(s, last.valueEnd);
        s.insert(at, nl + indent + member);
        s.insert(last.valueEnd, L",");
    }
}

/**
 * \brief Fits a multi-line literal into the file.
 *
 * Every line after the first gets \p indent in front, and the line breaks
 * become the ones the file uses, so a generated array sits at the depth of
 * its key and a CRLF file stays CRLF.
 */
std::wstring Reindent(std::wstring_view literal, const std::wstring& indent,
                      const std::wstring& nl) {
    std::wstring out;
    out.reserve(literal.size() + 16);
    for (const wchar_t c : literal) {
        if (c == L'\r') continue;
        if (c == L'\n') {
            out += nl;
            out += indent;
        } else {
            out += c;
        }
    }
    return out;
}

/// Recursive part of \ref SetValue.
bool SetIn(std::wstring& s, size_t open, const std::vector<std::wstring>& path, size_t depth,
           std::wstring_view literal, std::wstring* error) {
    ObjectInfo info;
    if (!Scanner(s).ReadObject(open, info)) {
        if (error) *error = L"Unexpected structure in the configuration file.";
        return false;
    }

    const std::wstring& key = path[depth];
    const bool lastKey = depth + 1 == path.size();

    // The parser lets the last duplicate win, so the last one is the one to change.
    const Member* found = nullptr;
    for (const Member& m : info.members) {
        if (m.key == key) found = &m;
    }

    const std::wstring nl = NewlineOf(s);

    if (found) {
        if (lastKey) {
            const std::wstring fitted = Reindent(literal, IndentOf(s, found->keyStart), nl);
            s.replace(found->valueStart, found->valueEnd - found->valueStart, fitted);
            return true;
        }
        if (found->valueStart >= s.size() || s[found->valueStart] != L'{') {
            if (error) *error = L"\"" + key + L"\" is not an object.";
            return false;
        }
        return SetIn(s, found->valueStart, path, depth + 1, literal, error);
    }

    // Missing: build the value from the inside out and append it here, at
    // the depth of its future siblings.
    const std::wstring indent = info.members.empty() ? IndentOf(s, info.open) + L"  "
                                                     : IndentOf(s, info.members.back().keyStart);
    std::wstring value = Reindent(literal, indent, nl);
    for (size_t k = path.size() - 1; k > depth; --k) {
        value = L"{ " + Quote(path[k]) + L": " + value + L" }";
    }
    InsertMember(s, info, Quote(key) + L": " + value);
    return true;
}

}  // namespace

bool SetValue(std::wstring& text, const std::vector<std::wstring>& path,
              std::wstring_view literal, std::wstring* error) {
    if (path.empty()) {
        if (error) *error = L"Empty key path.";
        return false;
    }

    // Never edit a file that does not parse: the scanner relies on it, and
    // writing into a broken file would only bury the original mistake.
    ParseResult result;
    const Value root = Parse(text, result);
    if (!result.ok) {
        if (error) {
            wchar_t buffer[256] = {};
            std::swprintf(buffer, 256, L"Line %zu, column %zu: %ls", result.line,
                          result.column, result.message.c_str());
            *error = buffer;
        }
        return false;
    }
    if (!root.is(Value::Type::Object)) {
        if (error) *error = L"The configuration must be a JSON object.";
        return false;
    }

    std::wstring copy = text;
    size_t open = 0;
    Scanner(copy).SkipTrivia(open);
    if (!SetIn(copy, open, path, 0, literal, error)) return false;

    // Belt and braces: what we wrote has to parse as well.
    Parse(copy, result);
    if (!result.ok) {
        if (error) *error = L"The change would break the file: " + result.message;
        return false;
    }
    text = std::move(copy);
    return true;
}

std::wstring Quote(std::wstring_view value) {
    std::wstring out;
    out.reserve(value.size() + 2);
    out += L'"';
    for (const wchar_t c : value) {
        switch (c) {
        case L'"':  out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (c < 0x20) {
                wchar_t buffer[8] = {};
                std::swprintf(buffer, 8, L"\\u%04x", static_cast<unsigned>(c));
                out += buffer;
            } else {
                out += c;
            }
            break;
        }
    }
    out += L'"';
    return out;
}

std::wstring NumberLiteral(double value, int decimals) {
    if (!std::isfinite(value)) return L"0";
    wchar_t buffer[64] = {};
    if (std::fabs(value - std::round(value)) < 1e-9) {
        std::swprintf(buffer, 64, L"%.0f", std::round(value));
        return buffer;
    }
    std::swprintf(buffer, 64, L"%.*f", decimals, value);
    std::wstring out = buffer;
    while (!out.empty() && out.back() == L'0') out.pop_back();
    if (!out.empty() && out.back() == L'.') out.pop_back();
    return out;
}

}  // namespace mfly::json
