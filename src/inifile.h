#pragma once
#include <windows.h>

// Writes a list section for the ACO Mod Menu ("Name=1\0# Heading\0...\0\0"). The section is taken away first:
// WritePrivateProfileSection replaces only the "key=value" lines and keeps every other line, so the "# ..." headings
// and notes of the lists written before would pile up at the end (game test 2026-12-23: [LookBodyType] had 38 old
// "# this skin has none" lines, shown by the Mod Menu as headings). The section then moves to the end of the file.
inline void WriteList(const wchar_t* section, const wchar_t* lines, const wchar_t* ini) {
    WritePrivateProfileStringW(section, nullptr, nullptr, ini);
    WritePrivateProfileSectionW(section, lines, ini);
}
