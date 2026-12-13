/**
 * \file JsonEditTest.cpp
 * \brief Checks for the in-place JSONC edits and the layout editor
 *        arithmetic behind the settings window, without a test framework.
 *
 * Exit code 0 means every check passed. Built as its own target
 * \c jsonedit_tests for the same reason \c overlay_tests is - see the note in
 * OverlayGeometryTest.cpp.
 */
#include <cstdio>
#include <string>

#include "Json.h"
#include "JsonEdit.h"
#include "LayoutEdit.h"

namespace {

int g_failures = 0;  ///< Number of failed checks.
int g_checks = 0;    ///< Number of checks run.

void Check(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::printf("FAILED  %s(%d): %s\n", file, line, text);
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)

using mfly::json::SetValue;

/// Applies one edit and returns the text, or "<error>" on failure.
std::wstring Edit(std::wstring text, std::vector<std::wstring> path, const wchar_t* literal) {
    if (!SetValue(text, path, literal)) return L"<error>";
    return text;
}

void ReplacesKeepingComments() {
    const std::wstring in =
        L"// head\n"
        L"{\n"
        L"  // delay\n"
        L"  \"hoverDelayMs\": 350, // trailing\n"
        L"  \"resize\": {\n"
        L"    \"stepPx\": 10,\n"
        L"    \"wheel\": true,\n"
        L"  },\n"
        L"}\n";
    CHECK(Edit(in, {L"hoverDelayMs"}, L"500") ==
          L"// head\n{\n  // delay\n  \"hoverDelayMs\": 500, // trailing\n"
          L"  \"resize\": {\n    \"stepPx\": 10,\n    \"wheel\": true,\n  },\n}\n");
    CHECK(Edit(in, {L"resize", L"wheel"}, L"false") ==
          L"// head\n{\n  // delay\n  \"hoverDelayMs\": 350, // trailing\n"
          L"  \"resize\": {\n    \"stepPx\": 10,\n    \"wheel\": false,\n  },\n}\n");
}

void InsertsMissingKeys() {
    // Trailing commas in the file: the new member gets one too.
    CHECK(Edit(L"{\n  \"a\": 1,\n}\n", {L"b"}, L"true") == L"{\n  \"a\": 1,\n  \"b\": true,\n}\n");
    // No trailing comma: a comma is added after the old last member.
    CHECK(Edit(L"{\n  \"a\": 1\n}\n", {L"b"}, L"true") == L"{\n  \"a\": 1,\n  \"b\": true\n}\n");
    // A comment after the last member stays on its line.
    CHECK(Edit(L"{\n  \"a\": 1 // one\n}\n", {L"b"}, L"2") ==
          L"{\n  \"a\": 1, // one\n  \"b\": 2\n}\n");
    // Empty objects.
    CHECK(Edit(L"{}", {L"a"}, L"1") == L"{ \"a\": 1 }");
    CHECK(Edit(L"{\n}\n", {L"a"}, L"1") == L"{\n  \"a\": 1\n}\n");
    // Missing intermediate object.
    CHECK(Edit(L"{\n  \"a\": 1,\n}\n", {L"resize", L"stepPx"}, L"20") ==
          L"{\n  \"a\": 1,\n  \"resize\": { \"stepPx\": 20 },\n}\n");
    // Inline object.
    CHECK(Edit(L"{ \"t\": { \"left\": 0 } }", {L"t", L"top"}, L"5") ==
          L"{ \"t\": { \"left\": 0, \"top\": 5 } }");
    // CRLF files stay CRLF.
    CHECK(Edit(L"{\r\n  \"a\": 1,\r\n}\r\n", {L"b"}, L"2") ==
          L"{\r\n  \"a\": 1,\r\n  \"b\": 2,\r\n}\r\n");
}

void SkipsLookalikes() {
    // Keys inside strings, comments and nested objects are not the target.
    const std::wstring in =
        L"{\n"
        L"  /* \"wheel\": 1 */\n"
        L"  \"name\": \"\\\"wheel\\\": 2\",\n"
        L"  \"layouts\": [ { \"wheel\": 3 } ],\n"
        L"  \"wheel\": 4,\n"
        L"}\n";
    const std::wstring out = Edit(in, {L"wheel"}, L"9");
    CHECK(out.find(L"\"wheel\": 9,") != std::wstring::npos);
    CHECK(out.find(L"\"wheel\": 3") != std::wstring::npos);
    CHECK(out.find(L"\"wheel\": 1 */") != std::wstring::npos);
}

void RefusesBrokenInput() {
    CHECK(Edit(L"{ \"a\": }", {L"a"}, L"1") == L"<error>");
    CHECK(Edit(L"{ \"a\": 1 }", {L"a", L"b"}, L"1") == L"<error>");
    CHECK(Edit(L"[1]", {L"a"}, L"1") == L"<error>");
    CHECK(Edit(L"{ \"a\": 1 }", {L"a"}, L"tru") == L"<error>");
}

void Literals() {
    using mfly::json::NumberLiteral;
    using mfly::json::Quote;
    CHECK(NumberLiteral(10) == L"10");
    CHECK(NumberLiteral(1.25) == L"1.25");
    CHECK(NumberLiteral(1.5) == L"1.5");
    CHECK(NumberLiteral(0.75) == L"0.75");
    CHECK(Quote(L"Ctrl+Alt+Z") == L"\"Ctrl+Alt+Z\"");
    CHECK(Quote(L"a\"b\\c") == L"\"a\\\"b\\\\c\"");
}

void ReindentsMultiLineValues() {
    // A generated array lands at the depth of its key, with the file's breaks.
    CHECK(Edit(L"{\r\n  \"t\": {\r\n    \"l\": 1,\r\n  },\r\n}", {L"t", L"l"}, L"[\n  1,\n]") ==
          L"{\r\n  \"t\": {\r\n    \"l\": [\r\n      1,\r\n    ],\r\n  },\r\n}");
    CHECK(Edit(L"{\n  \"a\": 1,\n}\n", {L"l"}, L"[\n  2,\n]") ==
          L"{\n  \"a\": 1,\n  \"l\": [\n    2,\n  ],\n}\n");
}

using mfly::PercentRect;
namespace le = mfly::layoutedit;

bool Is(const PercentRect& z, double l, double t, double w, double h) {
    auto same = [](double a, double b) { return a - b < 0.001 && b - a < 0.001; };
    return same(z.left, l) && same(z.top, t) && same(z.width, w) && same(z.height, h);
}

void MovesLines() {
    // Halves: the middle line moves both.
    std::vector<PercentRect> z = le::Preset(0);
    CHECK(le::MoveEdge(z, 0, le::Edge::Right, 60) == 60);
    CHECK(Is(z[0], 0, 0, 60, 100) && Is(z[1], 60, 0, 40, 100));

    // Large + two: the long line moves all three, the short one only two.
    z = le::Preset(2);
    le::MoveEdge(z, 1, le::Edge::Left, 70);
    CHECK(Is(z[0], 0, 0, 70, 100) && Is(z[1], 70, 0, 30, 50) && Is(z[2], 70, 50, 30, 50));
    le::MoveEdge(z, 1, le::Edge::Bottom, 40);
    CHECK(Is(z[0], 0, 0, 70, 100) && Is(z[1], 70, 0, 30, 40) && Is(z[2], 70, 40, 30, 60));

    // Quarters: the upper half of the middle line is a line of its own.
    z = le::Preset(3);
    le::MoveEdge(z, 0, le::Edge::Right, 40);
    CHECK(Is(z[0], 0, 0, 40, 50) && Is(z[1], 40, 0, 60, 50));
    CHECK(Is(z[2], 0, 50, 50, 50) && Is(z[3], 50, 50, 50, 50));

    // Limits: no zone below 1 percent, the screen edge holds.
    z = le::Preset(0);
    CHECK(le::MoveEdge(z, 0, le::Edge::Right, 120) == 99);
    CHECK(le::MoveEdge(z, 0, le::Edge::Left, -5) == 0);
}

void SplitsAndRemoves() {
    std::vector<PercentRect> z = le::Preset(4);
    CHECK(le::Split(z, 0, true));
    CHECK(z.size() == 2 && Is(z[0], 0, 0, 50, 100) && Is(z[1], 50, 0, 50, 100));
    CHECK(le::Split(z, 1, false));
    CHECK(z.size() == 3 && Is(z[1], 50, 0, 50, 50) && Is(z[2], 50, 50, 50, 50));

    // The neighbour below takes the place of the removed zone.
    CHECK(le::Remove(z, 1));
    CHECK(z.size() == 2 && Is(z[1], 50, 0, 50, 100));
    CHECK(le::Remove(z, 0));
    CHECK(z.size() == 1 && Is(z[0], 0, 0, 100, 100));
    CHECK(!le::Remove(z, 0));
}

void Snaps() {
    CHECK(le::Snap(49.2) == 50);
    CHECK(le::Snap(33.9) == 33.33);
    CHECK(le::Snap(41.6) == 42);
}

void WritesLayouts() {
    le::LayoutText a{L"Halves", {}, L"", le::Preset(0)};
    le::LayoutText b{L"Wide", {L"primary", L"2"}, L"stack", le::Preset(4)};
    const std::wstring text = le::ToJson({a, b});
    CHECK(text ==
          L"[\n"
          L"  {\n"
          L"    \"name\": \"Halves\",\n"
          L"    \"zones\": [\n"
          L"      { \"left\": 0, \"top\": 0, \"width\": 50, \"height\": 100 },\n"
          L"      { \"left\": 50, \"top\": 0, \"width\": 50, \"height\": 100 },\n"
          L"    ],\n"
          L"  },\n"
          L"  {\n"
          L"    \"name\": \"Wide\",\n"
          L"    \"monitors\": [\"primary\", 2],\n"
          L"    \"overlap\": \"stack\",\n"
          L"    \"zones\": [\n"
          L"      { \"left\": 0, \"top\": 0, \"width\": 100, \"height\": 100 },\n"
          L"    ],\n"
          L"  },\n"
          L"]");
    CHECK(le::ToJson({}) == L"[]");

    // And it parses back.
    mfly::json::ParseResult r;
    mfly::json::Parse(L"{ \"layouts\": " + text + L" }", r);
    CHECK(r.ok);
}

}  // namespace

int main() {
    ReindentsMultiLineValues();
    MovesLines();
    SplitsAndRemoves();
    Snaps();
    WritesLayouts();
    ReplacesKeepingComments();
    InsertsMissingKeys();
    SkipsLookalikes();
    RefusesBrokenInput();
    Literals();
    std::printf("%d of %d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
