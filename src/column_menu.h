// Header menu categories use column types, never the current display order.
#pragma once
#include "ui_spec.h"

namespace ui {
enum ColumnGroup { CommonColumns, TagColumns, HistoryColumns, FileColumns, ThemeColumns, PackColumns };
inline constexpr const wchar_t* kColumnGroups[] = {
    L"", L"More tags", L"Listening history", L"File details", L"Theme columns", L"Pack columns"
};

constexpr ColumnGroup ColumnMenuGroup(int type) {
    if (type >= kColumnCount) return PackColumns;
    if (type >= kColCover && type <= kColApolloTag) return ThemeColumns;
    if (type == 9 || (type >= 14 && type <= 16)) return HistoryColumns;  // Plays, Last played, Date added, Skips
    if (type == 7 || (type >= 17 && type <= 20)) return FileColumns;  // Codec, Bitrate through Path
    if ((type >= 10 && type <= 13) || (type >= 21 && type <= 24)) return TagColumns;
    return CommonColumns;
}
}  // namespace ui
