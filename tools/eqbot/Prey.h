// What a bot hunts (eqbot hunt): the zone's own rule for prey that teaches nothing, and how far it is worth walking.
#ifndef EQBOT_PREY_H
#define EQBOT_PREY_H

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

#endif
