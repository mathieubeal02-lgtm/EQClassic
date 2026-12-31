// Unit tests for tools/eqbot/BotMap.h (the bot's ground, walls, paths and steering) on a small map
// written here in the zone's .map format: a floor, and a pocket of three walls open away from the goal.
#include "../tools/eqbot/BotMap.h"
#include "../tools/eqbot/Character.h"
#include "../tools/eqbot/Prey.h"
#include "../tools/eqbot/Shopping.h"
#include "../tools/eqbot/Spells.h"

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

	// up a ramp of 6 for 4, with the lower floor going on under it: onto it by long steps too, not under it
	faces.clear();
	Tri(-200, -200, 0, 200, -200, 0, 200, 200, 0);
	Tri(-200, -200, 0, 200, 200, 0, -200, 200, 0);
	Tri(0, -200, 0, 20, -200, 30, 20, 200, 30);
	Tri(0, -200, 0, 20, 200, 30, 0, 200, 0);
	Tri(20, -200, 30, 200, -200, 30, 200, 200, 30);
	Tri(20, -200, 30, 200, 200, 30, 20, 200, 30);
	Tri(-200, -200, 60, 200, -200, 60, 200, 200, 60);
	Tri(-200, -200, 60, 200, 200, 60, -200, 200, 60);
	BotMap ramp;
	EXPECT(WriteMap(file) && ramp.Load(file));
	remove(file);
	EXPECT(ramp.Covered());
	for (float s = 3; s < 16; s += 2)
	{
		BotWalker up;
		up.solid = true;
		x = -50; y = 0; feet = 0;
		for (steps = 0; steps < 100 && BotMap::Dist(x, y, 60, 0) > 1; steps++)
			up.Walk(ramp, x, y, feet, 60, 0, s, steps * 250L, 30);
		EXPECT(BotMap::Dist(x, y, 60, 0) <= 1 && feet == 30);
	}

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

	// a goal too far for one search, from a tunnel that opens away from it: leg by leg, without going through
	{
		faces.clear();
		Tri(-400, -400, 0, 4000, -400, 0, 4000, 400, 0);
		Tri(-400, -400, 0, 4000, 400, 0, -400, 400, 0);
		Wall(-60, 20, 20, 20);
		Wall(20, 20, 20, -20);
		Wall(20, -20, -60, -20);
		BotMap wide;
		EXPECT(WriteMap("botmap_far.map") && wide.Load("botmap_far.map"));
		remove("botmap_far.map");
		BotWalker far;
		x = 0; y = 0; feet = 0; through = 0;
		for (steps = 0; steps < 600 && BotMap::Dist(x, y, 3800, 100) > 1; steps++)
			through += far.Walk(wide, x, y, feet, 3800, 100, 11, steps * 250L).through;
		EXPECT(BotMap::Dist(x, y, 3800, 100) <= 1 && through == 0 && steps < 420);
	}

	// Prey.h: green as the zone says it, a level worth a detour, green ones last
	EXPECT(ConsGreen(6, 2) && !ConsGreen(6, 3) && ConsGreen(13, 7) && !ConsGreen(13, 8) && ConsGreen(50, 36) && !ConsGreen(50, 37));
	EXPECT(PreyCost(100, 6, 5) < PreyCost(100, 6, 3) && PreyCost(100, 6, 3) < PreyCost(400, 6, 5));
	EXPECT(PreyCost(1500, 6, 3) < PreyCost(10, 6, 1) && PreyCost(10, 6, 2) < PreyCost(50, 6, 1));
	// a rat at our feet that three players are nearer to is theirs; still ours when there is nothing else
	EXPECT(PreyCost(300, 6, 5) < PreyCost(20, 6, 5, 3) && PreyCost(20, 6, 5, 3) < PreyCost(20, 6, 1));
	// what we pass by: beside the walk, behind us, past its end, and no walk at all
	EXPECT(fabsf(DistToWalk(50, 30, 0, 0, 100, 0) - 30) < 0.01f && fabsf(DistToWalk(-40, 30, 0, 0, 100, 0) - 50) < 0.01f);
	EXPECT(fabsf(DistToWalk(103, 4, 0, 0, 100, 0) - 5) < 0.01f && fabsf(DistToWalk(3, 4, 0, 0, 0, 0) - 5) < 0.01f);
	EXPECT(TooStrong(8, 11, false) && !TooStrong(8, 10, false) && TooStrong(8, 9, true) && !TooStrong(8, 8, true));
	EXPECT(CommonName("a_rat") && CommonName("giant_water_moccasin") && !CommonName("Gwynn_Marthank") && !CommonName(""));
	EXPECT(TeamPrey(8, 8) && TeamPrey(8, 7) && !TeamPrey(8, 6) && TeamPrey(7, 8));
	EXPECT(SoloMax(1) == 1 && SoloMax(5) == 5 && SoloMax(6) == 4 && SoloMax(9) == 7);
	EXPECT(SoloMax(5, true) == 5 && SoloMax(8, true) == 7 && SoloMax(10, true) == 9 && SoloMax(11, true) == 9 && SoloMax(12, true) == 10);
	EXPECT(SoloMax(12, true, true) == 8 && SoloMax(14, true, true) == 10 && SoloMax(10, true, true) == 9);
	// our corpse: the equipment from anywhere, three odds and ends only next to us, an empty one never
	EXPECT(CorpseWorth(23, 4000, false) && !CorpseWorth(3, 1500, false) && CorpseWorth(3, 100, false) && !CorpseWorth(0, 10, false));
	EXPECT(!CorpseWorth(56, 4000, true) && CorpseWorth(23, 700, true) && !CorpseWorth(3, 700, true) && CorpseWorth(3, 100, true));	// dressed again
	{
		float tx = 0, ty = 0;
		EXPECT(PassRound(0, 0, 1000, 0, 200, 30, tx, ty) && fabsf(tx - 200) < 0.01f && ty < -80);	// on our left: by its right
		EXPECT(PassRound(0, 0, 1000, 0, 200, -30, tx, ty) && ty > 80);
		EXPECT(!PassRound(0, 0, 1000, 0, 200, 120, tx, ty) && !PassRound(0, 0, 1000, 0, -50, 0, tx, ty) && !PassRound(0, 0, 1000, 0, 600, 0, tx, ty));
	}
	{
		Detour d;
		EXPECT(!d.Walking(0, 0, 1000));
		d.Start(7, 100, 0, 0, 0, 32.5f, 1000);
		EXPECT(d.Walking(50, 0, 3000) && !d.Past(7, 3000));
		EXPECT(!d.Walking(90, 0, 4000) && d.id == 0 && d.Past(7, 4000) && !d.Past(7, 15000));	// there
		d.Start(8, 100, 0, 0, 0, 32.5f, 20000);
		EXPECT(!d.Walking(0, 0, 40000) && d.Past(8, 40000));	// it leads nowhere
	}
	EXPECT(Kin("an_orc_warrior", "an_orc_cleric") && Kin("a_kobold_hunter", "a_lesser_kobold") && !Kin("a_giant_rat", "a_large_rat") && !Kin("an_orc_warrior", "a_zombie"));
	EXPECT(HelpersAllowed(9, 1) == 0 && HelpersAllowed(9, 2) == 0 && HelpersAllowed(9, 3) == 1 && HelpersAllowed(3, 1) == 1);
	EXPECT(WorthInviting(9, "Botae", 1, 3, 8, "Botai", 50) && !WorthInviting(9, "Botai", 1, 3, 9, "Botae", 50) && WorthInviting(9, "Botai", 2, 3, 9, "Botae", 50));
	EXPECT(!WorthInviting(9, "Botae", 3, 3, 9, "Botai", 50) && !WorthInviting(9, "Botae", 1, 3, 5, "Botai", 50) && !WorthInviting(9, "Botae", 1, 3, 9, "Botai", 900));
	// the warrior leads whatever its name; the trolls, all of one class, by name as before
	EXPECT(WorthInviting(3, "Botcz", 1, 3, 3, "Botca", 50, PullRank(1), PullRank(2)) && !WorthInviting(3, "Botca", 1, 3, 3, "Botcz", 50, PullRank(2), PullRank(1)));
	EXPECT(WorthInviting(9, "Botae", 1, 3, 9, "Botai", 50, PullRank(10), PullRank(10)) && !WorthInviting(9, "Botai", 1, 3, 9, "Botae", 50, PullRank(10), PullRank(10)));
	// two pairs that hunt where groups of four do: one of the two leaders joins the other, never both
	EXPECT(PairJoins(2, 4, "Botcc", "Botbz") && !PairJoins(2, 4, "Botbz", "Botcc") && !PairJoins(3, 4, "Botcc", "Botbz") && !PairJoins(2, 3, "Botcc", "Botbz"));
	EXPECT(MonsterGuard("a_gnoll_guardsman03") && MonsterGuard("an_elite_gnoll_guard01") && !MonsterGuard("Guard_Kellot") && !MonsterGuard("a_guard"));
	// a beginner with a weapon is not one who lost everything
	EXPECT(Equipped(2, 1, true) && !Equipped(2, 1, false) && !Equipped(5, 6, true) && Equipped(9, 7, false));
	EXPECT(BareCaution(1, 1, true) == 0 && BareCaution(4, 2, true) == 1 && BareCaution(8, 2, true) == 4 && BareCaution(8, 5, true) == 2 && BareCaution(8, 12, true) == 0 && BareCaution(1, 0, false) == 4);
	// Character.h: World refuses a character whose statistics do not add up (CheckCharCreateInfo)
	{
		unsigned char st[7];
		StartingStats(*FindBotRace("human"), *FindBotClass("warrior"), st);	// STR STA CHA DEX INT AGI WIS
		EXPECT(st[0] == 110 && st[1] == 85 && st[2] == 75 && st[3] == 75 && st[4] == 75 && st[5] == 80 && st[6] == 75);
		StartingStats(*FindBotRace("human"), *FindBotClass("wizard"), st);
		EXPECT(st[0] == 75 && st[1] == 85 && st[4] == 115);
		StartingStats(*FindBotRace("halfelf"), *FindBotClass("ranger"), st);
		EXPECT(st[0] == 95 && st[1] == 80 && st[5] == 100 && st[3] == 85 && st[6] == 65);
		EXPECT(MayBe(*FindBotRace("halfelf"), *FindBotClass("druid")) && !MayBe(*FindBotRace("halfelf"), *FindBotClass("cleric")) && !FindBotClass("shaman"));
		int reuse;
		EXPECT(SpecialAttack(1, 1, reuse) == 30 && SpecialAttack(7, 5, reuse) == 38 && reuse == 9000 && SpecialAttack(2, 9, reuse) == 0);
	}
	{
		// the rat of the Qeynos Hills: seen at 24,419 with heading 157, walking (3); 104 s later the zone had it about 720 units away
		float x = 24, y = 419;
		WalkOn(x, y, 157, 3, 104);
		EXPECT(fabsf(x + 444) < 5 && fabsf(y + 125) < 5);
		x = y = 0;
		WalkOn(x, y, 64, 3, 10);
		EXPECT(fabsf(x - 69) < 0.1f && fabsf(y) < 0.1f);
	}
	EXPECT(ForClass("Sneed_Galliway", "warrior") && ForClass("Kragie_Rolana/cleric+paladin", "paladin") && !ForClass("Kragie_Rolana/cleric+paladin", "pal") && !ForClass("Rosdaria_Sepria/wizard", "cleric"));
	EXPECT(AttacksFirst(-0x300) && AttacksFirst(-0x200) && !AttacksFirst(-0x100) && !AttacksFirst(-1) && !AttacksFirst(0) && !AttacksFirst(0x500));

	// Spells.h: a shaman of level 8 wants what it lacks of its level, holds the best of each line, and keeps mana to heal
	{
		std::set<int> pages;
		pages.insert(200);
		EXPECT(WantsScroll(10, 8, pages, 275) && !WantsScroll(10, 4, pages, 275) && !WantsScroll(10, 8, pages, 17) && !WantsScroll(10, 8, pages, 200) && !WantsScroll(10, 8, pages, 341));
		EXPECT(WantsSpells(10, 1, pages) && WantsSpells(2, 8, pages) && !WantsSpells(1, 8, pages) && !WantsSpells(7, 8, pages));
		pages.insert(275); pages.insert(274); pages.insert(40); pages.insert(266);
		EXPECT(!WantsSpells(10, 8, pages) && WantsSpells(10, 9, pages));
		pages.insert(17); pages.insert(283);
		EXPECT(BestSpell(10, 8, pages, kLineHeal)->id == 200 && BestSpell(10, 9, pages, kLineHeal)->id == 17);
		EXPECT(BestSpell(10, 13, pages, kLineArmor)->id == 274 && BestSpell(10, 14, pages, kLineArmor)->id == 283 && !WantsScroll(10, 14, pages, 274));
		EXPECT(SpellsToHold(10, 8, pages).size() == 5 && SpellsToHold(10, 8, pages)[0]->id == 200 && SpellsToHold(1, 8, pages).empty());
		// a cleric buffs the warrior of its group, not another cleric; a wizard's shield is its own
		EXPECT(BuffsOther(*FindSpell(2, 202), 1, 4) && !BuffsOther(*FindSpell(2, 202), 2, 4) && !BuffsOther(*FindSpell(12, 288), 1, 4));
		EXPECT(BuffsOther(*FindSpell(2, 202), 3, 8) && !BuffsOther(*FindSpell(2, 202), 3, 9));	// (a paladin has it at 9)
		std::set<int> frost;
		frost.insert(54); frost.insert(372);
		EXPECT(BestSpell(12, 3, frost, kLineNuke)->id == 54 && WantsScroll(12, 4, frost, 376) && !WantsScroll(12, 3, frost, 376));
		const BotSpell *rift = FindSpell(10, 275), *light = FindSpell(10, 17);
		EXPECT(NukeNow(*rift, light, 65, 80, false) && !NukeNow(*rift, light, 64, 80, false) && !NukeNow(*rift, light, 200, 80, true) && !NukeNow(*rift, light, 200, 10, false));
		unsigned char scroll[292] = { 0 };
		scroll[194] = 20; scroll[220] = 275 & 0xff; scroll[221] = 275 >> 8;
		EXPECT(ScrollSpell(scroll, 292) == 275 && ScrollSpell(scroll, 220) == 0);
		scroll[194] = 3;
		EXPECT(ScrollSpell(scroll, 292) == 0);
	}

	// a better weapon: a quarter better, within half of the purse
	{
		std::vector<Offer> shop;
		shop.push_back(Offer{ 0, 6017, 280, 1u << 13 | 1u << 14, 14.3f });	// splintering club
		shop.push_back(Offer{ 1, 6019, 3391, 1u << 13 | 1u << 14, 17 });
		shop.push_back(Offer{ 2, 6351, 6200, 1u << 13 | 1u << 14, 21 });	// fine steel morning star
		shop.push_back(Offer{ 3, 2164, 1300, 1u << 17 });
		EXPECT(PickUpgrade(shop, 14.3f, 50000) == 2 && PickUpgrade(shop, 14.3f, 12000) == -1 && PickUpgrade(shop, 13, 12000) == 1);
		EXPECT(PickUpgrade(shop, 21, 50000) == -1 && PickUpgrade(shop, 0, 100) == -1);
		unsigned char club[292] = { 0 };
		club[190] = 28; club[191] = 4; club[194] = 3;
		EXPECT(fabsf(WeaponPower(club, 292) - 14.29f) < 0.01f && WantsWeapon(WeaponPower(club, 292), 6400) && !WantsWeapon(21, 50000) && !WantsWeapon(14, 6000));
		club[194] = 4;
		EXPECT(WeaponPower(club, 292) == 0);
	}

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
		// a warrior that lost its sword: it saves for another before it buys a tunic
		EXPECT(PickOffer(shop, bare, 350, slot, true) == 0 && slot == 13);
		EXPECT(PickOffer(shop, bare, 100, slot, true) == -1);
		EXPECT(PickOffer(std::vector<Offer>(shop.begin() + 2, shop.end()), bare, 10000, slot, true) == -1);
		EXPECT(PickOffer(std::vector<Offer>(shop.begin() + 2, shop.end()), bare, 10000, slot) == 1 && slot == 17);
		EXPECT(PickOffer(shop, armed, 4500, slot, true) == 2 && slot == 17);
		EXPECT(LivesByWeapon(1) && LivesByWeapon(9) && !LivesByWeapon(7) && !LivesByWeapon(2) && !LivesByWeapon(12));
		EXPECT(EmptyBuySlots(bare) == 14 && EmptyBuySlots(armed) == 13);
	}

	if (failures)
		printf("%d failure(s)\n", failures);
	else
		printf("botmap: all passed\n");
	return failures ? 1 : 0;
}
