// Who a bot is: what `eqbot create` sends World for a race and a class, and what each class does in a fight and a group.
#ifndef EQBOT_CHARACTER_H
#define EQBOT_CHARACTER_H

#include <cstddef>
#include <cstring>
#include <string>

struct BotRace { const char* name; int id; int base[7]; };	// STR STA AGI DEX WIS INT CHA, as World's CheckCharCreateInfo
struct BotClass
{
	const char* name;
	int id;
	int bonus[7];	// on top of the race's
	int points;		// to spend: all of them on `main`, World allows it
	int main;		// index in the seven
	int deity;		// of the people of Qeynos: Karana, and no god for the monks
};

inline const BotRace* FindBotRace(const std::string& name)
{
	static const BotRace k[] = {
		{ "human", 1, { 75, 75, 75, 75, 75, 75, 75 } },
		{ "halfelf", 7, { 70, 70, 90, 85, 60, 75, 75 } },
	};
	for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
		if (name == k[i].name) return &k[i];
	return 0;
}

inline const BotClass* FindBotClass(const std::string& name)
{
	static const BotClass k[] = {
		{ "warrior", 1, { 10, 10, 5, 0, 0, 0, 0 }, 25, 0, 207 },
		{ "cleric", 2, { 5, 5, 0, 0, 10, 0, 0 }, 30, 4, 207 },
		{ "paladin", 3, { 10, 5, 0, 0, 5, 0, 10 }, 20, 0, 207 },
		{ "ranger", 4, { 5, 10, 10, 0, 5, 0, 0 }, 20, 0, 207 },
		{ "druid", 6, { 0, 10, 0, 0, 10, 0, 0 }, 30, 4, 207 },
		{ "monk", 7, { 5, 5, 10, 10, 0, 0, 0 }, 20, 0, 396 },
		{ "rogue", 9, { 0, 0, 10, 10, 0, 0, 0 }, 30, 0, 207 },
		{ "wizard", 12, { 0, 10, 0, 0, 0, 10, 0 }, 30, 5, 207 },
	};
	for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
		if (name == k[i].name) return &k[i];
	return 0;
}

// Humans take any of these classes; half-elves are neither clerics, monks nor wizards (World's ClassRaceLookupTable).
inline bool MayBe(const BotRace& r, const BotClass& c)
{
	return r.id == 1 || (c.id != 2 && c.id != 7 && c.id != 12);
}

// The seven statistics in the order of the profile: STR STA CHA DEX INT AGI WIS.
inline void StartingStats(const BotRace& r, const BotClass& c, unsigned char out[7])
{
	int s[7];
	for (int i = 0; i < 7; i++)
		s[i] = r.base[i] + c.bonus[i] + (i == c.main ? c.points : 0);
	static const int order[7] = { 0, 1, 6, 3, 5, 2, 4 };
	for (int i = 0; i < 7; i++)
		out[i] = (unsigned char)s[order[i]];
}

// Men and women, and eight faces: always the same ones for a name.
inline void Looks(const std::string& name, int& gender, int& face)
{
	unsigned h = 2166136261u;
	for (size_t i = 0; i < name.size(); i++)
		h = (h ^ (unsigned char)name[i]) * 16777619u;
	gender = (h >> 8) & 1;
	face = (h >> 16) & 7;
}

// Who draws the monster and leads: warriors, paladins and shadow knights, then those who hit, then druids, then who wears cloth or heals.
inline int PullRank(int cls)
{
	switch (cls)
	{
	case 1: case 3: case 5: return 0;
	case 6: return 2;
	case 2: case 11: case 12: case 13: case 14: return 3;
	}
	return 1;
}

inline bool Heals(int cls) { return cls == 2 || cls == 6 || cls == 10; }

// The attack a class has besides its weapon (CombatAbility_Struct, type): the zone does the rest. 0: none.
// Kick 30, round kick 38, tiger claw 52. The client lets a kick go every 8 seconds, a round kick 9, a tiger claw 7.
inline int SpecialAttack(int cls, int level, int& reuseMs)
{
	reuseMs = 8000;
	if (cls == 1 || (cls == 4 && level >= 5))
		return 30;
	if (cls == 7)
	{
		if (level >= 10) { reuseMs = 7000; return 52; }
		if (level >= 5) { reuseMs = 9000; return 38; }
		return 30;
	}
	return 0;
}

inline bool Taunts(int cls) { return cls == 1 || cls == 3 || cls == 5; }

// Bare-handed, they save for a weapon before anything else (warrior, paladin, ranger, shadow knight, rogue). A monk's fists
// do better, and the money of the others goes to their spells first.
inline bool LivesByWeapon(int cls) { return cls == 1 || (cls >= 3 && cls <= 5) || cls == 9; }

#endif
