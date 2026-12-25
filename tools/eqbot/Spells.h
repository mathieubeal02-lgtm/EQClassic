// The spells a bot casts (eqbot hunt): which ones its class and level give, which it holds ready, which it still has to
// buy. Figures from spdat.eff; the scrolls are sold in Grobb (Tokun and Hoart, next to Barsk).
#ifndef EQBOT_SPELLS_H
#define EQBOT_SPELLS_H

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

enum SpellLine { kLineHeal, kLineNuke, kLineArmor, kLineStrength, kLineStamina, kLineDexterity };	// one of each line at a time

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
};

inline const std::vector<BotSpell>& BotSpells()
{
	static const std::vector<BotSpell> k = {
		{ 200, "Minor_Healing", 2, 1, kLineHeal, 10, 1000, 2500, 10, 0, false },
		{ 54, "Frost_Bolt", 12, 1, kLineNuke, 10, 1500, 2500, 8, 0, false },
		{ 200, "Minor_Healing", 10, 1, kLineHeal, 10, 1000, 2500, 10, 0, false },
		{ 40, "Strengthen", 10, 1, kLineStrength, 10, 2000, 2250, 0, 27, true },
		{ 266, "Dexterous_Aura", 10, 1, kLineDexterity, 10, 3000, 2250, 0, 27, true },
		{ 275, "Frost_Rift", 10, 5, kLineNuke, 15, 1750, 2500, 13, 0, true },
		{ 274, "Scale_Skin", 10, 5, kLineArmor, 25, 2500, 2250, 0, 27, true },
		{ 17, "Light_Healing", 10, 9, kLineHeal, 25, 2000, 2500, 30, 0, true },
		{ 279, "Spirit_of_Bear", 10, 9, kLineStamina, 40, 5000, 2250, 0, 36, true },
		{ 282, "Spirit_Strike", 10, 14, kLineNuke, 75, 2450, 2500, 75, 0, true },
		{ 283, "Turtle_Skin", 10, 14, kLineArmor, 50, 5000, 2250, 0, 36, true },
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
		if (all[i].cls == cls && all[i].line == line && all[i].level <= level && book.count(all[i].id) && (!best || all[i].level > best->level))
			best = &all[i];
	return best;
}

// What to hold in the gems: the best of each line, the heal and the nuke first.
inline std::vector<const BotSpell*> SpellsToHold(int cls, int level, const std::set<int>& book)
{
	std::vector<const BotSpell*> out;
	for (int line = kLineHeal; line <= kLineDexterity; line++)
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

#endif
