// What a new character is given (table starting_items, read by Database::SetStartingItems): who each line is for.
// Pure functions, tested in tests/starting_items_test.cpp.
#ifndef STARTING_ITEMS_H
#define STARTING_ITEMS_H

#include <cstring>

const int kFirstPackSlot = 22, kLastPackSlot = 29;	// the eight general slots; 30 and up are not the character's own

// The city a starting zone belongs to, "" where the race has no other city to choose. Humans and half-elves can start in
// two or three, whose guilds each send their own letter.
inline const char* StartingCity(const char* zone)
{
	static const char* const k[][2] = {
		{ "qeynos", "qeynos" }, { "qeynos2", "qeynos" }, { "qcat", "qeynos" }, { "qrg", "qeynos" },
		{ "freportn", "freeport" }, { "freportw", "freeport" }, { "freporte", "freeport" },
		{ "gfaydark", "kelethin" },
	};
	for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
		if (!strcmp(zone, k[i][0])) return k[i][1];
	return "";
}

// A line's deity: 0 for all, 207 for the followers of Karana only, -201 for all but those of Bertoxxulous.
// Its city: "" for all.
inline bool StartingItemFits(int lineDeity, const char* lineCity, int deity, const char* zone)
{
	if (lineDeity > 0 ? lineDeity != deity : lineDeity < 0 && -lineDeity == deity) return false;
	return !*lineCity || !strcmp(lineCity, StartingCity(zone));
}

#endif
