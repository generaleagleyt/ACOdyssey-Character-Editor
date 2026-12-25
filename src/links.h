#pragma once
// A record's links in memory: where an outfit or a look keeps the handles of the records it links (live 2026-12-23).
//
// A BuildTable object (an outfit, a hero's _VisualMaster look) does not hold its links itself: a small holder object
// does, {the record's object, 1.0f, 0, 0, ptr, 0x20001, ptr, +0x38 -> its list of link handles}. The holder is one of
// the objects loaded from the record's file and is not reachable from the record's object; it was found from 0x50 to
// 0x39E790 bytes away (the file's objects span a few MB), so it is looked for outward from the object, nearest first.
// The list holds handles (file id at +0x10) in the file's link order, with an odd word between them now and then
// (Kassandra's look: Body, Selector, Outfit, a word, Head).
#include <cstdint>

namespace links {

// The place in `obj`'s list of links that holds the handle of record `from` (a file id): 0 = not found (logged once
// per search). index = its slot. The holder found is remembered for the object.
uintptr_t Find(uintptr_t obj, unsigned long long from, int& index, const char* whose);

}  // namespace links
