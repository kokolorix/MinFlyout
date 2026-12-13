/**
 * \file LayoutEdit.cpp
 * \ingroup config
 * \brief Implementation of the layout editor arithmetic.
 */
#include "LayoutEdit.h"

#include <algorithm>
#include <cmath>

#include "JsonEdit.h"

namespace mfly::layoutedit {
namespace {

/// Two positions closer than this are the same line.
constexpr double kEps = 0.01;

/// Smallest zone the editor produces, per axis.
constexpr double kMinSize = 1.0;

/// \return \p v rounded to two decimals, the precision the file is written in.
double Round2(double v) { return std::round(v * 100.0) / 100.0; }

bool Same(double a, double b) { return std::fabs(a - b) < kEps; }

/// Start and end of a zone across the axis an edge moves along.
void Across(const PercentRect& z, Edge e, double& from, double& to) {
    if (Horizontal(e)) {
        from = z.top;
        to = z.top + z.height;
    } else {
        from = z.left;
        to = z.left + z.width;
    }
}

/// One edge of one zone that moves with the line.
struct Moving {
    size_t zone;
    Edge edge;
};

/// \return The opposite side of \p e.
Edge Opposite(Edge e) {
    switch (e) {
    case Edge::Left: return Edge::Right;
    case Edge::Right: return Edge::Left;
    case Edge::Top: return Edge::Bottom;
    default: return Edge::Top;
    }
}

/// Sets one edge of \p z to \p pos, keeping the opposite edge in place.
void SetEdge(PercentRect& z, Edge e, double pos) {
    switch (e) {
    case Edge::Left:
        z.width = Round2(z.left + z.width - pos);
        z.left = Round2(pos);
        break;
    case Edge::Right:
        z.width = Round2(pos - z.left);
        break;
    case Edge::Top:
        z.height = Round2(z.top + z.height - pos);
        z.top = Round2(pos);
        break;
    case Edge::Bottom:
        z.height = Round2(pos - z.top);
        break;
    }
}

}  // namespace

double EdgePos(const PercentRect& z, Edge e) {
    switch (e) {
    case Edge::Left: return z.left;
    case Edge::Top: return z.top;
    case Edge::Right: return z.left + z.width;
    default: return z.top + z.height;
    }
}

double MoveEdge(std::vector<PercentRect>& zones, size_t index, Edge edge, double pos) {
    if (index >= zones.size()) return pos;
    const double line = EdgePos(zones[index], edge);

    // Collect every edge on this line that is connected to the grabbed one.
    std::vector<Moving> moving{{index, edge}};
    bool grew = true;
    while (grew) {
        grew = false;
        for (size_t i = 0; i < zones.size(); ++i) {
            for (Edge e : {edge, Opposite(edge)}) {
                if (!Same(EdgePos(zones[i], e), line)) continue;
                const bool known = std::any_of(moving.begin(), moving.end(), [&](const Moving& m) {
                    return m.zone == i && m.edge == e;
                });
                if (known) continue;

                double from = 0, to = 0;
                Across(zones[i], e, from, to);
                for (const Moving& m : moving) {
                    double mf = 0, mt = 0;
                    Across(zones[m.zone], m.edge, mf, mt);
                    if (std::min(to, mt) - std::max(from, mf) > kEps) {
                        moving.push_back({i, e});
                        grew = true;
                        break;
                    }
                }
            }
        }
    }

    // Limits: every zone keeps kMinSize, and the line stays on the screen.
    double lo = std::min(0.0, line);
    double hi = std::max(100.0, line);
    for (const Moving& m : moving) {
        const double other = EdgePos(zones[m.zone], Opposite(m.edge));
        if (m.edge == Edge::Left || m.edge == Edge::Top) {
            hi = std::min(hi, other - kMinSize);
        } else {
            lo = std::max(lo, other + kMinSize);
        }
    }
    if (lo > hi) return line;  // already as small as it gets
    pos = Round2(std::clamp(pos, lo, hi));

    for (const Moving& m : moving) SetEdge(zones[m.zone], m.edge, pos);
    return pos;
}

bool Split(std::vector<PercentRect>& zones, size_t index, bool sideBySide) {
    if (index >= zones.size()) return false;
    PercentRect& z = zones[index];
    PercentRect second = z;
    if (sideBySide) {
        if (z.width < 2 * kMinSize) return false;
        const double half = Round2(z.width / 2.0);
        second.left = Round2(z.left + half);
        second.width = Round2(z.width - half);
        z.width = half;
    } else {
        if (z.height < 2 * kMinSize) return false;
        const double half = Round2(z.height / 2.0);
        second.top = Round2(z.top + half);
        second.height = Round2(z.height - half);
        z.height = half;
    }
    zones.insert(zones.begin() + static_cast<std::ptrdiff_t>(index) + 1, second);
    return true;
}

bool Remove(std::vector<PercentRect>& zones, size_t index) {
    if (index >= zones.size() || zones.size() < 2) return false;
    const PercentRect z = zones[index];

    for (size_t i = 0; i < zones.size(); ++i) {
        if (i == index) continue;
        PercentRect& n = zones[i];
        const bool sameRows = Same(n.top, z.top) && Same(n.height, z.height);
        const bool sameCols = Same(n.left, z.left) && Same(n.width, z.width);
        if (sameRows && Same(n.left + n.width, z.left)) {         // neighbour on the left
            n.width = Round2(n.width + z.width);
        } else if (sameRows && Same(z.left + z.width, n.left)) {  // on the right
            n.left = z.left;
            n.width = Round2(n.width + z.width);
        } else if (sameCols && Same(n.top + n.height, z.top)) {   // above
            n.height = Round2(n.height + z.height);
        } else if (sameCols && Same(z.top + z.height, n.top)) {   // below
            n.top = z.top;
            n.height = Round2(n.height + z.height);
        } else {
            continue;
        }
        break;
    }
    zones.erase(zones.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

double Snap(double pos) {
    static const double kSticky[] = {0.0, 25.0, 100.0 / 3.0, 50.0, 200.0 / 3.0, 75.0, 100.0};
    for (const double s : kSticky) {
        if (std::fabs(pos - s) <= 1.0) return Round2(s);
    }
    return std::round(pos);
}

std::vector<std::wstring> PresetNames() {
    return {L"Halves", L"Thirds", L"Large + two", L"Quarters", L"Full screen"};
}

std::vector<PercentRect> Preset(size_t which) {
    switch (which) {
    case 0: return {{0, 0, 50, 100}, {50, 0, 50, 100}};
    case 1: return {{0, 0, 33.33, 100}, {33.33, 0, 33.34, 100}, {66.67, 0, 33.33, 100}};
    case 2: return {{0, 0, 66, 100}, {66, 0, 34, 50}, {66, 50, 34, 50}};
    case 3: return {{0, 0, 50, 50}, {50, 0, 50, 50}, {0, 50, 50, 50}, {50, 50, 50, 50}};
    case 4: return {{0, 0, 100, 100}};
    default: return {};
    }
}

std::wstring ToJson(const std::vector<LayoutText>& layouts) {
    if (layouts.empty()) return L"[]";

    using json::NumberLiteral;
    using json::Quote;

    std::wstring out = L"[\n";
    for (const LayoutText& layout : layouts) {
        out += L"  {\n";
        out += L"    \"name\": " + Quote(layout.name) + L",\n";
        if (!layout.monitors.empty()) {
            out += L"    \"monitors\": [";
            for (size_t i = 0; i < layout.monitors.size(); ++i) {
                const std::wstring& m = layout.monitors[i];
                const bool number = !m.empty() && m.size() < 4 &&
                                    std::all_of(m.begin(), m.end(),
                                                [](wchar_t c) { return c >= L'0' && c <= L'9'; });
                out += (i ? L", " : L"") + (number ? m : Quote(m));
            }
            out += L"],\n";
        }
        if (!layout.overlap.empty() && layout.overlap != L"smallest") {
            out += L"    \"overlap\": " + Quote(layout.overlap) + L",\n";
        }
        out += L"    \"zones\": [\n";
        for (const PercentRect& z : layout.zones) {
            out += L"      { \"left\": " + NumberLiteral(z.left) + L", \"top\": " +
                   NumberLiteral(z.top) + L", \"width\": " + NumberLiteral(z.width) +
                   L", \"height\": " + NumberLiteral(z.height) + L" },\n";
        }
        out += L"    ],\n";
        out += L"  },\n";
    }
    out += L"]";
    return out;
}

}  // namespace mfly::layoutedit
