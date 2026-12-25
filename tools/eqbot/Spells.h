// The spells a bot casts (eqbot hunt): which ones its class and level give, which it holds ready, which it still has to
// buy. Figures from spdat.eff. The scrolls: Grobb (Tokun and Hoart, next to Barsk), Qeynos (clerics: Kragie_Rolana and
// Henlom_Visrek in the north; wizards: Rosdaria_Sepria in the south), the Surefall Glade (druids, rangers: Raken, Sallah).
#ifndef EQBOT_SPELLS_H
#define EQBOT_SPELLS_H

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

enum SpellLine { kLineHeal, kLineNuke, kLineArmor, kLineStrength, kLineStamina, kLineDexterity, kLineHealth, kLineEnd };	// one of each line at a time

struct BotSpell
{
	int id;
	const char* name;
	int cls, level;		// class 1-15, and the level that class gets it at
	SpellLine line;
	int mana, castMs, recoverMs;	// (the gems are dark for recoverMs after the cast)
	int power;			// hit points healed or taken, about, at that level
	int minutes;		// how long a buff lasts
	bool sold;			// (else the bot was given it)
	bool self;			// only on oneself: the others are cast on the group too
};

inline const std::vector<BotSpell>& BotSpells()
{
	static const std::vector<BotSpell> k = {
		{ 200, "Minor_Healing", 2, 1, kLineHeal, 10, 1000, 2500, 10, 0, true, false },
		{ 14, "Strike", 2, 1, kLineNuke, 12, 1500, 2500, 7, 0, true, false },
		{ 202, "Courage", 2, 1, kLineHealth, 12, 2000, 2500, 0, 27, true, false },
		{ 17, "Light_Healing", 2, 5, kLineHeal, 25, 2000, 2500, 30, 0, true, false },
		{ 560, "Furor", 2, 5, kLineNuke, 20, 1750, 2500, 18, 0, true, false },
		{ 11, "Holy_Armor", 2, 5, kLineArmor, 20, 2000, 2250, 0, 15, true, false },
		{ 219, "Center", 2, 9, kLineHealth, 40, 4000, 2500, 0, 27, true, false },
		{ 12, "Healing", 2, 14, kLineHeal, 60, 3000, 2500, 95, 0, true, false },
		{ 16, "Smite", 2, 14, kLineNuke, 70, 2450, 2500, 80, 0, true, false },
		{ 200, "Minor_Healing", 3, 9, kLineHeal, 10, 1000, 2500, 10, 0, true, false },
		{ 202, "Courage", 3, 9, kLineHealth, 12, 2000, 2500, 0, 27, true, false },
		{ 200, "Minor_Healing", 4, 9, kLineHeal, 10, 1000, 2500, 10, 0, true, false },
		{ 26, "Skin_like_Wood", 4, 9, kLineHealth, 10, 3000, 2250, 0, 27, true, false },
		{ 200, "Minor_Healing", 6, 1, kLineHeal, 10, 1000, 2500, 10, 0, true, false },
		{ 93, "Burst_of_Flame", 6, 1, kLineNuke, 7, 1500, 2500, 4, 0, true, false },
		{ 26, "Skin_like_Wood", 6, 1, kLineHealth, 10, 3000, 2250, 0, 27, true, false },
		{ 92, "Burst_of_Fire", 6, 5, kLineNuke, 15, 1750, 2500, 14, 0, true, false },
		{ 17, "Light_Healing", 6, 9, kLineHeal, 25, 2000, 2500, 30, 0, true, false },
		{ 91, "Ignite", 6, 9, kLineNuke, 30, 2100, 2500, 33, 0, true, false },
		{ 268, "Strength_of_Earth", 6, 9, kLineStrength, 40, 5000, 2250, 0, 27, true, false },
		{ 263, "Skin_like_Rock", 6, 14, kLineHealth, 60, 5000, 2500, 0, 36, true, false },
		{ 372, "Shock_of_Frost", 12, 1, kLineNuke, 8, 1100, 2500, 6, 0, true, false },
		{ 54, "Frost_Bolt", 12, 1, kLineNuke, 10, 1800, 2500, 7, 0, true, false },
		{ 288, "Minor_Shielding", 12, 1, kLineArmor, 10, 2500, 2250, 0, 27, true, true },
		{ 376, "Shock_of_Fire", 12, 4, kLineNuke, 15, 1350, 2500, 15, 0, true, false },
		{ 656, "Shock_of_Ice", 12, 8, kLineNuke, 30, 1850, 2500, 36, 0, true, false },
		{ 246, "Lesser_Shielding", 12, 8, kLineArmor, 25, 4000, 2250, 0, 24, true, true },
		{ 383, "Shock_of_Lightning", 12, 12, kLineNuke, 60, 2200, 2500, 80, 0, true, false },
		{ 200, "Minor_Healing", 10, 1, kLineHeal, 10, 1000, 2500, 10, 0, false, false },
		{ 40, "Strengthen", 10, 1, kLineStrength, 10, 2000, 2250, 0, 27, true, false },
		{ 266, "Dexterous_Aura", 10, 1, kLineDexterity, 10, 3000, 2250, 0, 27, true, false },
		{ 275, "Frost_Rift", 10, 5, kLineNuke, 15, 1750, 2500, 13, 0, true, false },
		{ 274, "Scale_Skin", 10, 5, kLineArmor, 25, 2500, 2250, 0, 27, true, false },
		{ 17, "Light_Healing", 10, 9, kLineHeal, 25, 2000, 2500, 30, 0, true, false },
		{ 279, "Spirit_of_Bear", 10, 9, kLineStamina, 40, 5000, 2250, 0, 36, true, false },
		{ 282, "Spirit_Strike", 10, 14, kLineNuke, 75, 2450, 2500, 75, 0, true, false },
		{ 283, "Turtle_Skin", 10, 14, kLineArmor, 50, 5000, 2250, 0, 36, true, false },
	};
	return k;
}

inline const BotSpell* FindSpell(int cls, int id)
{
	const std::vector<BotSpell>& all = BotSpells();
	for (size_t i = 0; i < all.size(); i++)
		if (all[i].cls == cls && all[i].id == id)
			return &all[i];
	return 0;
}

// The best spell of a line that the book holds and the level allows.
inline const BotSpell* BestSpell(int cls, int level, const std::set<int>& book, SpellLine line)
{
	const BotSpell* best = 0;
	const std::vector<BotSpell>& all = BotSpells();
	for (size_t i = 0; i < all.size(); i++)
		if (all[i].cls == cls && all[i].line == line && all[i].level <= level && book.count(all[i].id) &&
		    (!best || all[i].level > best->level || (all[i].level == best->level && all[i].power > best->power)))
			best = &all[i];
	return best;
}

// What to hold in the gems: the best of each line, the heal and the nuke first.
inline std::vector<const BotSpell*> SpellsToHold(int cls, int level, const std::set<int>& book)
{
	std::vector<const BotSpell*> out;
	for (int line = kLineHeal; line < kLineEnd; line++)
		if (const BotSpell* s = BestSpell(cls, level, book, (SpellLine)line))
			out.push_back(s);
	return out;
}

// Is that scroll one to buy or to scribe? One our level can cast, better than what the book has of its line.
inline bool WantsScroll(int cls, int level, const std::set<int>& book, int spell)
{
	const BotSpell* s = FindSpell(cls, spell);
	if (!s || s->level > level || book.count(spell))
		return false;
	const BotSpell* have = BestSpell(cls, level, book, s->line);
	return !have || have->level < s->level;
}

// Is there something at the spell merchants for us?
inline bool WantsSpells(int cls, int level, const std::set<int>& book)
{
	const std::vector<BotSpell>& all = BotSpells();
	for (size_t i = 0; i < all.size(); i++)
		if (all[i].sold && all[i].cls == cls && WantsScroll(cls, level, book, all[i].id))
			return true;
	return false;
}

// The spell of a scroll, from the item's bytes (type 20 at 194, the spell at 220); 0 for anything else.
inline int ScrollSpell(const unsigned char* it, size_t size)
{
	return size >= 222 && it[194] == 20 ? it[220] | (it[221] << 8) : 0;
}

// A nuke is worth its mana on what teaches something and is not nearly dead, and leaves two heals in reserve.
inline bool NukeNow(const BotSpell& nuke, const BotSpell* heal, int mana, int mobHp, bool green)
{
	return !green && mobHp > 12 && mana >= nuke.mana + (heal ? 2 * heal->mana : 0);
}

// Is that buff of ours one for this member of the group? Not when the spell is for ourselves, nor when it can cast it too.
inline bool BuffsOther(const BotSpell& s, int cls, int level)
{
	const BotSpell* own = FindSpell(cls, s.id);
	return !s.self && !(own && own->level <= level);
}

#endif
