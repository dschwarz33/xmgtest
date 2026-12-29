#pragma once

namespace ktc::oasis_curve::view {
// The schema has four fields: version, temperatures, fan and pump.
inline constexpr int fileFields=4;
// RGB chart colors match the application and identify one channel in every representation.
inline constexpr auto background="#101e28",grid="#2a4451",axis="#a5becb";
inline constexpr auto fan="#59dfc3",pump="#78b7ff",live="#ffb872";
// Logical pixel height leaves room for the duty labels at each 10 percentage point interval.
inline constexpr int chartHeight=204,chartPreferredHeight=244;
// Chart margins in logical pixels allow for axis labels and the live cursor.
inline constexpr int left=60,right=32,top=20,bottom=32;
// Logical pixel radii of the plot corners, marker dots and their drag targets.
inline constexpr int rounding=10,dot=5,hit=14;
// Intrachart offsets for axis labels and tooltip positioning, in logical pixels.
inline constexpr int inset=8,tipGap=12;
// Grid spacing in percentage points keeps a maximum of six horizontal lines.
inline constexpr int tick=10;
// Distinguish the editable curve from the second channel without hiding it.
inline constexpr double selectedWidth=3.0,otherWidth=2.0,edgeWidth=1.5;
// Alpha units (0..255) for the upper end of the fill below the selected curve.
inline constexpr int shade=64;
// Width of the indicated horizontal label, in logical pixels.
inline constexpr int labelWidth=48;
// Tick label half height in units of one font line.
inline constexpr double half=0.5;
// Layout gaps and margins in logical pixels match the compact OASIS panel.
inline constexpr int gap=8;
// Rows of the duty table, starting immediately below its temperature header.
inline constexpr int fanRow=1,pumpRow=2;
// The live source uses one fractional degree, matching the dashboard.
inline constexpr int decimals=1;
}
