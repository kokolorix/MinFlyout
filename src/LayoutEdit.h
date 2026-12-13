/**
 * \file LayoutEdit.h
 * \ingroup config
 * \brief The arithmetic behind the layout editor of the settings window.
 *
 * Moving a line between zones, splitting and removing a zone, the presets and
 * writing the layouts back as JSONC. Kept free of Windows dependencies, like
 * the overlay arithmetic it builds on, so it can be tested on its own.
 *
 * All values are percentages of the monitor, as in the configuration file.
 */
#pragma once

#include <string>
#include <vector>

#include "OverlayGeometry.h"  // PercentRect

namespace mfly::layoutedit {

/// One side of a zone.
enum class Edge { Left, Top, Right, Bottom };

/// \return \c true for Edge::Left and Edge::Right, the edges that move along x.
inline bool Horizontal(Edge e) { return e == Edge::Left || e == Edge::Right; }

/// A layout as the editor holds it and writes it.
struct LayoutText {
    std::wstring name;                  ///< Caption below the miniature.
    std::vector<std::wstring> monitors; ///< Selectors; empty means every monitor.
    std::wstring overlap;               ///< "front" or "stack"; empty or "smallest" is the default.
    std::vector<PercentRect> zones;     ///< The zones, in drawing order.
};

/**
 * \brief Where an edge of a zone lies.
 * \param z The zone.
 * \param e The edge.
 * \return Its position in percent along the edge's axis.
 */
double EdgePos(const PercentRect& z, Edge e);

/**
 * \brief Moves a line between zones.
 *
 * The edge \p edge of zone \p index moves to \p pos, and with it every edge of
 * another zone that lies on the same line and touches it - directly or through
 * a chain of such edges. So dragging the line between the halves resizes both,
 * the long line of "Large + two" moves all three zones, and in the quarters
 * the upper half of the middle line moves on its own.
 *
 * \p pos is limited so that no zone involved shrinks below 1 percent, and to
 * 0 ... 100 unless the line already lay outside.
 *
 * \param[in,out] zones The zones.
 * \param[in]     index Zone whose edge was grabbed.
 * \param[in]     edge  The grabbed edge.
 * \param[in]     pos   Where the line should go.
 * \return Where the line ended up.
 */
double MoveEdge(std::vector<PercentRect>& zones, size_t index, Edge edge, double pos);

/**
 * \brief Splits a zone in two halves.
 * \param[in,out] zones      The zones; the new half is inserted right after \p index.
 * \param[in]     index      Zone to split.
 * \param[in]     sideBySide \c true for a left and a right half, \c false for top and bottom.
 * \return \c false if the zone is too small to split.
 */
bool Split(std::vector<PercentRect>& zones, size_t index, bool sideBySide);

/**
 * \brief Removes a zone, letting a neighbour take its place.
 *
 * A neighbour that shares one full side with the zone grows over it, so the
 * screen stays tiled. Without such a neighbour the zone just goes.
 *
 * \param[in,out] zones The zones.
 * \param[in]     index Zone to remove.
 * \return \c false for the last remaining zone, which stays.
 */
bool Remove(std::vector<PercentRect>& zones, size_t index);

/**
 * \brief Snaps a dragged position to something worth having.
 *
 * Within one percent of a quarter, a third or a half the line sticks there;
 * otherwise it goes to the nearest whole percent.
 */
double Snap(double pos);

/// \return The names of the presets, in the order \ref Preset takes them.
std::vector<std::wstring> PresetNames();

/// \return The zones of preset \p which, see \ref PresetNames; empty if out of range.
std::vector<PercentRect> Preset(size_t which);

/**
 * \brief Writes layouts as a JSONC array, in the style of the template.
 *
 * Lines are separated by \c \\n and carry only the indentation inside the
 * array; mfly::json::SetValue fits them to the depth of the key. Selectors
 * that are whole numbers are written as numbers.
 *
 * \param layouts The layouts.
 * \return The array literal.
 */
std::wstring ToJson(const std::vector<LayoutText>& layouts);

}  // namespace mfly::layoutedit
