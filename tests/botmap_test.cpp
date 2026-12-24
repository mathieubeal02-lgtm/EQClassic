// Unit tests for tools/eqbot/BotMap.h (the bot's ground, walls, paths and steering) on a small map
// written here in the zone's .map format: a floor, and a pocket of three walls open away from the goal.
#include "../tools/eqbot/BotMap.h"
#include "../tools/eqbot/Prey.h"
#include "../tools/eqbot/Shopping.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>

static int failures = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static std::vector<float> faces;

static void Tri(float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz)
{
	float f[13] = { ax, ay, az, bx, by, bz, cx, cy, cz, 0, 0, 1, 0 };	// the plane is not read by BotMap
	faces.insert(faces.end(), f, f + 13);
}

// A wall from (x1, y1) to (x2, y2), 50 high
static void Wall(float x1, float y1, float x2, float y2)
{
	Tri(x1, y1, 0, x2, y2, 0, x2, y2, 50);
	Tri(x1, y1, 0, x2, y2, 50, x1, y1, 50);
}

// The faces so far, as a zone's .map file
static bool WriteMap(const char* file)
{
	FILE* f = fopen(file, "wb");
	if (!f)
		return false;
	unsigned char head[14] = { 0, 0, 0, 1 };	// version 0x01000000, then the face count; no quadtree
	uint32_t n = (uint32_t)(faces.size() / 13);
	memcpy(head + 4, &n, 4);
	bool ok = fwrite(head, sizeof(head), 1, f) == 1 && fwrite(&faces[0], sizeof(float), faces.size(), f) == faces.size();
	return fclose(f) == 0 && ok;
}

int main()
{
	Tri(-200, -200, 0, 200, -200, 0, 200, 200, 0);
	Tri(-200, -200, 0, 200, 200, 0, -200, 200, 0);
	Wall(-20, -40, -20, 40);	// the pocket's back, between the start and the goal
	Wall(-80, 40, -20, 40);
	Wall(-80, -40, -20, -40);
	const char* file = "botmap_test.map";
	EXPECT(WriteMap(file));

	BotMap map;
	EXPECT(map.Load(file));
	remove(file);
	EXPECT(map.Ground(0, 0, 10) == 0);
	EXPECT(map.Ground(0, 0, -1) == BotMap::kNoGround);
	EXPECT(map.Ground(500, 0, 10) == BotMap::kNoGround);
	EXPECT(map.Blocked(-30, 0, 4, 0, 0, 4));
	EXPECT(!map.Blocked(-30, 0, 60, 0, 0, 60));	// over the wall
	float z;
	EXPECT(!map.Walkable(-30, 0, 0, 60, 0, 8, 4, z));
	EXPECT(map.Walkable(-30, 0, 0, -60, 0, 8, 4, z) && z == 0);

	// a path out of the pocket and round it, every leg walkable
	std::vector<std::pair<float, float> > path = map.Path(-30, 0, 0, 60, 0, 0, 8, 4, 8000, BotMap::kGrid);
	EXPECT(path.size() >= 2);
	if (!path.empty())
	{
		EXPECT(path.back().first == 60 && path.back().second == 0);
		float x = -30, y = 0, h = 0, length = 0;
		for (size_t i = 0; i < path.size(); i++)
		{
			EXPECT(map.Walkable(x, y, h, path[i].first, path[i].second, 8, 4, h));
			length += BotMap::Dist(x, y, path[i].first, path[i].second);
			x = path[i].first; y = path[i].second;
		}
		EXPECT(length < 260);	// out past the pocket's end (x < -80), round its corner and on: about 230
	}
	// a goal off the map: none (the search stops at its budget)
	EXPECT(map.Path(-30, 0, 0, 500, 0, 0, 8, 4, 2000, BotMap::kGrid).empty());

	// the walker gets there without going through
	BotWalker walker;
	float x = -30, y = 0, feet = 0;
	int through = 0, steps = 0;
	for (; steps < 200 && BotMap::Dist(x, y, 60, 0) > 1; steps++)
		through += walker.Walk(map, x, y, feet, 60, 0, 7.5f, steps * 250L).through;
	EXPECT(BotMap::Dist(x, y, 60, 0) <= 1);
	EXPECT(through == 0);
	EXPECT(feet == 0);

	// a covered place: a floor under a roof, cut by a wall whose only door is 6 wide, off the coarse grid
	faces.clear();
	Tri(-200, -200, 0, 200, -200, 0, 200, 200, 0);
	Tri(-200, -200, 0, 200, 200, 0, -200, 200, 0);
	Tri(-200, -200, 20, 200, 200, 20, 200, -200, 20);	// the ceiling: it faces down
	Tri(-200, -200, 20, -200, 200, 20, 200, 200, 20);
	Tri(-200, -200, 30, 200, -200, 30, 200, 200, 30);
	Tri(-200, -200, 30, 200, 200, 30, -200, 200, 30);
	Tri(-200, -200, 60, 200, -200, 60, 200, 200, 60);
	Tri(-200, -200, 60, 200, 200, 60, -200, 200, 60);
	Wall(0, -200, 0, 9);
	Wall(0, 15, 0, 200);
	BotMap dungeon;
	EXPECT(WriteMap(file) && dungeon.Load(file));
	remove(file);
	EXPECT(dungeon.Covered());
	EXPECT(!map.Covered());
	EXPECT(dungeon.Ground(-50, 0, 10) == 0);
	EXPECT(dungeon.Ground(-50, 0, 25) == 0);	// not the ceiling's top
	EXPECT(dungeon.Ground(-50, 0, 35) == 30);
	// found from wherever we stand: the grid is laid on the zone, not on us
	for (int i = 0; i < 8; i++)
	{
		path = dungeon.Path(-50.0f - i, -3.0f + i, 0, 50, 0, 0, 8, 4, 30000, BotMap::kFineGrid);
		EXPECT(!path.empty());
		float px = -50.0f - i, py = -3.0f + i, h = 0;
		for (size_t k = 0; k < path.size(); k++)
		{
			EXPECT(dungeon.Walkable(px, py, h, path[k].first, path[k].second, 8, 4, h));
			px = path[k].first; py = path[k].second;
		}
	}
	// the same place one floor up is another place, and there is no stair
	EXPECT(dungeon.Path(-50, 0, 0, 50, 0, 30, 8, 4, 30000, BotMap::kFineGrid).empty());
	// a solid walker stays before a goal it cannot reach, and says so
	BotWalker solid;
	solid.solid = true;
	x = -50; y = 0; feet = 0;
	bool stuck = false;
	through = 0;
	for (steps = 0; steps < 60 && !stuck; steps++)
	{
		BotWalker::Step r = solid.Walk(dungeon, x, y, feet, 50, 100, 7.5f, steps * 250L, 30);
		stuck = r.stuck;
		through += r.through;
	}
	EXPECT(stuck && through == 0 && x < 0);
	// and goes through the door to one it can
	solid.Reset();
	for (steps = 60; steps < 200 && BotMap::Dist(x, y, 50, 0) > 1; steps++)
		through += solid.Walk(dungeon, x, y, feet, 50, 0, 7.5f, steps * 250L, 0).through;
	EXPECT(BotMap::Dist(x, y, 50, 0) <= 1 && through == 0);

	// a zone line on the way: round it, never in it; and out of it for who stands inside
	map.lines.push_back(BotMap::Line{ 70, 0, 12 });
	EXPECT(!map.Walkable(30, 0, 0, 110, 0, BotWalker::kStepUp, BotWalker::kEye, z));
	EXPECT(map.Walkable(70, 0, 0, 110, 0, BotWalker::kStepUp, BotWalker::kEye, z));
	std::vector<std::pair<float, float> > round = map.Path(30, 0, 0, 110, 0, 0, BotWalker::kStepUp, BotWalker::kEye, 30000, BotMap::kGrid);
	EXPECT(!round.empty());
	x = 30; y = 0; feet = 0;
	BotWalker careful;
	bool crossed = false;
	for (steps = 0; steps < 60 && BotMap::Dist(x, y, 110, 0) > 1; steps++)
	{
		careful.Walk(map, x, y, feet, 110, 0, 5, steps * 250L);
		crossed = crossed || map.InLine(x, y);
	}
	EXPECT(BotMap::Dist(x, y, 110, 0) <= 1 && !crossed);

	// Prey.h: green as the zone says it, a level worth a detour, green ones last
	EXPECT(ConsGreen(6, 2) && !ConsGreen(6, 3) && ConsGreen(13, 7) && !ConsGreen(13, 8) && ConsGreen(50, 36) && !ConsGreen(50, 37));
	EXPECT(PreyCost(100, 6, 5) < PreyCost(100, 6, 3) && PreyCost(100, 6, 3) < PreyCost(400, 6, 5));
	EXPECT(PreyCost(1500, 6, 3) < PreyCost(10, 6, 1) && PreyCost(10, 6, 2) < PreyCost(50, 6, 1));
	// a rat at our feet that three players are nearer to is theirs; still ours when there is nothing else
	EXPECT(PreyCost(300, 6, 5) < PreyCost(20, 6, 5, 3) && PreyCost(20, 6, 5, 3) < PreyCost(20, 6, 1));

	// Shopping.h: the weapon first, within the purse, then armor; nothing for a slot that is taken or an empty purse
	{
		std::vector<Offer> shop;
		shop.push_back(Offer{ 0, 6017, 300, 1u << 13 | 1u << 14 });	// club
		shop.push_back(Offer{ 1, 6019, 3400, 1u << 13 | 1u << 14 });	// mace
		shop.push_back(Offer{ 2, 2164, 1300, 1u << 17 });	// tunic
		shop.push_back(Offer{ 3, 2028, 2600, 1u << 17 });	// better tunic
		std::set<int> bare, armed;
		armed.insert(13);
		int slot = 0;
		EXPECT(PickOffer(shop, bare, 1000, slot) == 0 && slot == 13);
		EXPECT(PickOffer(shop, bare, 10000, slot) == 1 && slot == 13);
		EXPECT(PickOffer(shop, armed, 4500, slot) == 2 && slot == 17);
		EXPECT(PickOffer(shop, armed, 10000, slot) == 3 && slot == 17);
		EXPECT(PickOffer(shop, armed, 1000, slot) == -1 && PickOffer(shop, bare, 100, slot) == -1);
		EXPECT(EmptyBuySlots(bare) == 14 && EmptyBuySlots(armed) == 13);
	}

	if (failures)
		printf("%d failure(s)\n", failures);
	else
		printf("botmap: all passed\n");
	return failures ? 1 : 0;
}
