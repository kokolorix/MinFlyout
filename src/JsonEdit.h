/**
 * \file JsonEdit.h
 * \ingroup config
 * \brief Changes single values in a JSONC text without touching the rest.
 *
 * The settings window writes the same file the user edits by hand, and that
 * file is mostly comments. Parsing it into a json::Value and printing it again
 * would throw every comment away, so a change is made in the text instead: the
 * value behind a key path is located and only its characters are replaced.
 * Comments, indentation, key order and trailing commas stay as they were.
 *
 * Like the parser this is free of Windows dependencies, so it can be tested on
 * its own.
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mfly::json {

/**
 * \brief Replaces or inserts one value in a JSONC text.
 *
 * \p path names the value from the root object down, e.g.
 * <code>{L"resize", L"stepPx"}</code>. If the value exists, its text is
 * replaced by \p literal. If the last key is missing, a member is appended to
 * its object with the indentation of its siblings; a missing intermediate
 * object is created the same way. If a key on the way exists but is not an
 * object, nothing is changed.
 *
 * A literal may span several lines, written with \c \\n and no indentation
 * of its own: every line after the first is indented like the key, and the
 * line breaks follow the file.
 *
 * \param[in,out] text    The JSONC document; changed only on success.
 * \param[in]     path    Keys from the root object down; not empty.
 * \param[in]     literal The new value as JSON text, e.g. \c true, \c 10 or
 *                        <code>"Ctrl+Alt+Z"</code> including the quotes. See
 *                        \ref Quote.
 * \param[out]    error   Reason on failure; may be \c nullptr.
 * \return \c true if \p text now holds the value.
 */
bool SetValue(std::wstring& text, const std::vector<std::wstring>& path,
              std::wstring_view literal, std::wstring* error = nullptr);

/**
 * \brief Turns a string into a JSON string literal, quotes included.
 * \param value The text.
 * \return The escaped literal.
 */
std::wstring Quote(std::wstring_view value);

/**
 * \brief Formats a number the way a person would type it into the file.
 *
 * Whole numbers come without a decimal point, everything else with at most
 * \p decimals places and no trailing zeros: \c 10, \c 1.25, \c 0.5.
 *
 * \param value    The number.
 * \param decimals Places after the point, at most.
 * \return The literal.
 */
std::wstring NumberLiteral(double value, int decimals = 2);

}  // namespace mfly::json
