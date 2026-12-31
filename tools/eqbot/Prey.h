// What a bot hunts (eqbot hunt): the zone's own rule for prey that teaches nothing, and how far it is worth walking.
#ifndef EQBOT_PREY_H
#define EQBOT_PREY_H

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

// A mob red to us that scowls at us attacks from 68 units (145 / sqrt(4.5), AddHateToCloseMobs in Zone/Source/NpcAI.cpp)
// and looks round every 1.25 s: a bot stays this far from it, and does not pass closer on its way.
const float kKeepAway = 100;
const float kPassBy = 85;

// How close the walk from a to b passes to p.
inline float DistToWalk(float px, float py, float ax, float ay, float bx, float by)
{
	float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
	float t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return sqrtf((ax + t * dx - px) * (ax + t * dx - px) + (ay + t * dy - py) * (ay + t * dy - py));
}

// Where a walking monster is after so many seconds: the zone moves it 2.3 units a second for each point of its animation
// (NPC::setMoving in Zone/Source/npc.cpp), towards its heading: 0 is up the y axis, 64 (of 256) up the x axis.
inline void WalkOn(float& x, float& y, int heading, int anim, float seconds)
{
	float a = heading * 3.14159265f / 128, d = anim * 2.3f * seconds;
	x += sinf(a) * d;
	y += cosf(a) * d;
}

// A named has a capital; a_rat, an_orc, but also giant_water_moccasin and orc_pawn, are of the common kind. (Bots left the
// giant moccasins alone: after a few hours these held every spawn point where their prey should have come back.)
inline bool CommonName(const char* name)
{
	return name[0] >= 'a' && name[0] <= 'z';
}

// Is that mob one to keep away from? Three levels above us; a named from one level above.
inline bool TooStrong(int myLevel, int mobLevel, bool named)
{
	return mobLevel >= myLevel + (named ? 1 : 3);
}

// Does an NPC that considers us so attack first? Only when threatening (-0x200) or scowling (-0x300): the values of the
// zone's answer (ProcessOP_Consider), 0 being indifferent, -1 apprehensive, -0x100 dubious.
inline bool AttacksFirst(int faction)
{
	return faction <= -0x200;
}

// Does a mob of that level con green, that is, give no experience? As the zone's GetLevelCon (Zone/Source/NpcAI.cpp).
inline bool ConsGreen(int myLevel, int mobLevel)
{
	int below = myLevel - mobLevel;
	return below >= (myLevel <= 12 ? 4 : myLevel <= 24 ? 6 : myLevel <= 40 ? 11 : myLevel <= 49 ? 12 : 14);
}

// The bot takes the prey with the lowest cost: the distance, and a detour for what teaches more. Experience goes with
// the square of the level: one level more is worth 60 units of walk; a green one is taken when nothing else is around.
// Another player nearer to it will probably have it: each one makes it 200 units farther.
inline float PreyCost(float distance, int myLevel, int mobLevel, int nearerPlayers = 0)
{
	distance += nearerPlayers * 200.0f;
	if (ConsGreen(myLevel, mobLevel))
		return distance + 2000;
	int below = myLevel - mobLevel;
	return distance + (below > 0 ? below * 60.0f : 0);
}

// Is it a fight for two or three? What is of our level or one below: a level 8 bot alone loses one in two to a level 7
// kobold. Others help then, instead of leaving it to who came first; never with a real player's prey.
const int kFighters = 3;
inline bool TeamPrey(int myLevel, int mobLevel)
{
	return mobLevel >= myLevel - 1;
}

// Monsters that come to each other's help: the zone goes by faction, we by what the name says (two orcs, two kobolds;
// rats and snakes never do). They come from 65 units (145 / sqrt(5), NpcAI.cpp), unless green to the one attacked.
const float kHelpRange = 75;
inline bool Kin(const std::string& a, const std::string& b)
{
	static const char* kPeoples[] = { "orc", "kobold", "froglok", "gnoll", "goblin", "lizard", "ervish", "madm", "bandit", "brigand", "pixie",
	                                  "brownie", "aviak", "minotaur", "ghoul", "zombie", "skeleton", "mumm" };
	for (size_t i = 0; i < sizeof(kPeoples) / sizeof(kPeoples[0]); i++)
		if (a.find(kPeoples[i]) != std::string::npos && b.find(kPeoples[i]) != std::string::npos)
			return true;
	return false;
}

// How many helpers may stand by a prey: none for one or two of us, one for three or four, two for more. Three orc
// warriors together killed three bots of level 11, who were above each of them.
inline int HelpersAllowed(int myLevel, int fighters)
{
	return myLevel <= 5 ? 1 : (fighters - 1) / 2;
}

// On the road: the point to walk to so as to pass a hostile mob at (mx, my) at a distance, on the side we are already
// on; false when the way from (x, y) to (gx, gy) does not come near it, or it is still far.
inline bool PassRound(float x, float y, float gx, float gy, float mx, float my, float& tx, float& ty)
{
	float dx = gx - x, dy = gy - y, d = sqrtf(dx * dx + dy * dy);
	float away = sqrtf((mx - x) * (mx - x) + (my - y) * (my - y));
	if (d < 1 || away > 250)
		return false;
	dx /= d; dy /= d;
	float ahead = std::min(d, 250.0f);
	if ((mx - x) * dx + (my - y) * dy < 0 || DistToWalk(mx, my, x, y, x + dx * ahead, y + dy * ahead) >= kPassBy)
		return false;
	float side = dx * (my - y) - dy * (mx - x) > 0 ? -1.0f : 1.0f;	// it is on our left: pass on its right
	tx = mx - dy * side * (kKeepAway + 20);
	ty = my + dx * side * (kKeepAway + 20);
	return true;
}

// A detour once chosen is walked to its end, for so long at most, and that mob forgotten for a while: with the choice
// made again at each step, a bot before a tree went to and fro between the detour and its road for ten minutes.
struct Detour
{
	int id = 0;	// the mob we pass (0: none)
	float x = 0, y = 0;
	long until = 0;
	std::map<int, long> past;	// passed, and until when we do not look at it again: longer each time (it stands in the only way)
	std::map<int, int> times;

	bool Walking(float meX, float meY, long now)
	{
		if (id && now < until && sqrtf((x - meX) * (x - meX) + (y - meY) * (y - meY)) > 15)
			return true;
		if (id)
		{
			int n = ++times[id];
			past[id] = now + 10000L * n * n;
		}
		id = 0;
		return false;
	}
	bool Past(int mob, long now) const { std::map<int, long>::const_iterator it = past.find(mob); return it != past.end() && now < it->second; }
	void Start(int mob, float tx, float ty, float meX, float meY, float speed, long now)
	{
		id = mob; x = tx; y = ty;
		until = now + 2000 + (long)(sqrtf((x - meX) * (x - meX) + (y - meY) * (y - meY)) / speed * 1500);
	}
};

// The monsters' own guards (a_gnoll_guardsman, an_elite_gnoll_guard): no townsfolk, prey or danger like the rest of their people.
inline bool MonsterGuard(const std::string& name)
{
	static const char* kPeoples[] = { "gnoll", "froglok", "kobold", "goblin", "lizard_man", "skelet", "zombie" };
	for (size_t i = 0; i < sizeof(kPeoples) / sizeof(kPeoples[0]); i++)
		if (CommonName(name.c_str()) && name.find(kPeoples[i]) != std::string::npos)
			return true;
	return false;
}

// Whom a hunter of a camp for groups invites: a bot of the same camp, of about its level. A bot alone invites only those after
// it (two of them would invite each other, and each lead a group of its own): who draws the monsters leads (PullRank), then the
// first in the alphabet; a leader, anyone.
inline bool WorthInviting(int myLevel, const std::string& me, int size, int wanted, int level, const std::string& name, float distance, int myRank = 0, int rank = 0)
{
	return size < wanted && distance < 800 && level >= myLevel - 3 && level <= myLevel + 3 && (size > 1 || myRank < rank || (myRank == rank && me < name));
}

// The leader of a pair is asked by another leader: where groups of four or more hunt, it joins them (its mate is asked next).
// Two pairs went on asking each other in vain for hours. The first by name stays, or both would leave.
inline bool PairJoins(int size, int wanted, const std::string& me, const std::string& inviter)
{
	return size == 2 && wanted >= 4 && inviter < me;
}

// The highest level a bot takes on alone. From level 6, two below: at level 8 it lost both its fights with level 8 giant
// moccasins and most of those with level 7 kobolds; at level 9 it wins against the kobolds. One below with a spell that hits,
// until level 10: at level 11 it won eight of nine fights with level 9 lizardmen, and lost all three with level 10 ones.
// One that heals itself (cleric, druid, shaman) from level 11: four below. The trolls of level 12 lost 23 of their 28 lone fights
// with the lizardman mystics of level 10, and won 38 of 44 with the warriors of level 9.
inline int SoloMax(int myLevel, bool nukes = false, bool heals = false)
{
	return myLevel <= 5 ? myLevel : myLevel - (heals && myLevel >= 11 ? 4 : nukes && myLevel < 11 ? 1 : 2);
}

// Does a bot have its equipment? One that lost nothing wears 12 to 15 things from level 5 on; a beginner has a weapon and its
// skin, and buys the rest from what it loots.
inline bool Equipped(int level, int worn, bool weapon)
{
	return worn >= 7 || (level <= 4 && weapon);
}

// How many levels lower it looks for prey without it.
inline int BareCaution(int level, int worn, bool weapon)
{
	if (worn >= 7 && weapon)
		return 0;
	if (level <= 4 && weapon)
		return level > 2 ? 1 : 0;
	return worn < 4 ? 4 : 2;
}

// Is a corpse of ours worth the walk? Without equipment, the one that has it (12 to 15 things, and the packs) from anywhere;
// dressed again, only what lies around: a bot crossed the kobolds' camp for a corpse with two things on it, and lost
// everything a second time. Three rat whiskers, only next to us.
inline bool CorpseWorth(int holds, float distance, bool dressed)
{
	return holds > 0 && distance < (holds < 6 ? 300 : dressed ? 1000 : 1e9f);
}

#endif
