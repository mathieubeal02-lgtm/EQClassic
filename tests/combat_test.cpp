// Unit tests for Zone/Source/CombatFormulas.cpp. Expected values are worked out by hand from the
// formulas (see CombatFormulas.h), and cross-checked against Quarm DB data where possible.
#include "../Zone/Include/CombatFormulas.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define EXPECT_EQ(a, b) do { long _a = (a), _b = (b); if (_a != _b) { printf("FAIL line %d: %s = %ld, want %ld\n", __LINE__, #a, _a, _b); failures++; } } while (0)
#define EXPECT_NEAR(a, b) do { double _a = (a), _b = (b); if (std::fabs(_a - _b) > 0.0005) { printf("FAIL line %d: %s = %f, want %f\n", __LINE__, #a, _a, _b); failures++; } } while (0)

int main()
{
	using namespace Combat;

	// NPC offense: level floor + strength, levels 46-50 flattened to 45, base capped at 320
	EXPECT_EQ(NpcOffense(1, 0, 0), 5);
	EXPECT_EQ(NpcOffense(10, 0, 0), 57);
	EXPECT_EQ(NpcOffense(48, 0, 0), 293);
	EXPECT_EQ(NpcOffense(60, 0, 0), 400);
	EXPECT_EQ(NpcOffense(10, 30, 5), 57 + 20 + 5);

	// Client offense: skill + ATK + (2*STR-150)/3 above 75 STR
	EXPECT_EQ(ClientOffense(50, 75, 0, 1, 10), 50);
	EXPECT_EQ(ClientOffense(50, 105, 10, 1, 10), 50 + 10 + 20);
	EXPECT_EQ(ClientOffense(200, 75, 0, 4, 60), 200 + 240 - 216);	// ranger 55+

	EXPECT_EQ(ToHit(10, 20, 0, false, 0), 37);
	EXPECT_EQ(ToHit(10, 20, 0, true, 1), 39);

	// NPC avoidance: level * 9 + 5, capped 400 up to 50 then 460
	EXPECT_EQ(NpcAvoidance(1, 0, 0), 14);
	EXPECT_EQ(NpcAvoidance(50, 0, 0), 400);
	EXPECT_EQ(NpcAvoidance(60, 0, 0), 460);

	// Client avoidance: Defense skill and AGI curve
	EXPECT_EQ(ClientAvoidance(0, 50, 10), 1);
	EXPECT_EQ(ClientAvoidance(225, 50, 50), 400);
	EXPECT_EQ(ClientAvoidance(0, 200, 50), 53);
	EXPECT_EQ(ClientAvoidance(0, 20, 50), 1);	// negative AGI part, floored

	// NPC mitigation: level curve, capped 200; DB AC only counts above 200 (Quarm: level 1 rat AC 5)
	EXPECT_EQ(NpcMitigation(1, 26, 0, 0), 5);
	EXPECT_EQ(NpcMitigation(10, 63, 0, 0), 30);
	EXPECT_EQ(NpcMitigation(20, 0, 0, 0), 67);
	EXPECT_EQ(NpcMitigation(60, 150, 0, 0), 200);
	EXPECT_EQ(NpcMitigation(60, 325, 0, 0), 325);

	// Client mitigation
	EXPECT_EQ(ClientMitigation(10, 1, 1, 30, 0, 30, 75, 50), 53);	// warrior: 40 + 10 + 3
	EXPECT_EQ(ClientMitigation(10, 1, 1, 300, 0, 0, 50, 50), 85);	// anti-twink cap
	EXPECT_EQ(ClientMitigation(10, 12, 1, 30, 30, 20, 50, 50), 30 + 10 + 10);	// wizard
	EXPECT_EQ(ClientMitigation(60, 1, 1, 600, 0, 0, 50, 50), 430);	// warrior cap above 50
	EXPECT_EQ(ClientMitigation(10, 1, 128, 0, 0, 0, 50, 50), 10);	// iksar

	// Hit chance
	EXPECT_NEAR(HitChance(100, 100), 1.0 - 110.0 / (110 * 1.21 * 2));
	EXPECT_NEAR(HitChance(10, 400), 20 * 1.21 / (410 * 2.0));

	// d20
	EXPECT_EQ(D20(9, 0, 5, 5), 20);	// best attack roll (offense + 4)
	EXPECT_EQ(D20(4, 0, 5, 5), 19);
	EXPECT_EQ(D20(0, 9, 5, 5), 1);
	for (int i = 0; i < 1000; i++)
	{
		int r = RollD20(50, 30);
		if (r < 1 || r > 20) { printf("FAIL RollD20 out of range: %d\n", r); failures++; break; }
	}

	// NPC damage from DB min/max: a level 1 rat (1-4) hits 1..4
	EXPECT_EQ(NpcBaseDamage(1, 4), 2);
	EXPECT_EQ(NpcDamageBonus(1, 4), 0);
	EXPECT_EQ(NpcDamageBonus(1, 4) + MeleeDamage(20, NpcBaseDamage(1, 4), 0), 4);
	EXPECT_EQ(NpcDamageBonus(1, 4) + MeleeDamage(1, NpcBaseDamage(1, 4), 0), 1);
	// Fish Ranamer (Quarm: 36-139): max d20 roll gives the DB max
	EXPECT_EQ(NpcDamageBonus(36, 139) + MeleeDamage(20, NpcBaseDamage(36, 139), 0), 139);

	// Client damage bonus
	EXPECT_EQ(ClientDamageBonus(27, 1, true, 40), 0);
	EXPECT_EQ(ClientDamageBonus(28, 1, false, 30), 1);
	EXPECT_EQ(ClientDamageBonus(40, 1, true, 40), 9);
	EXPECT_EQ(ClientDamageBonus(40, 12, true, 40), 0);	// wizard

	// Client multiplier never lowers damage and respects the cap
	for (int i = 0; i < 1000; i++)
	{
		int d = ClientDamageMultiplier(100, 300, 50, 1);
		if (d < 100 || d > 210) { printf("FAIL multiplier out of range: %d\n", d); failures++; break; }
	}

	// Reach: playable races are 5 whatever their size; others 6 x size / 5
	EXPECT_NEAR(BoundingRadius(1, 0.0f), 5.0);
	EXPECT_NEAR(BoundingRadius(9, 8.0f), 5.0);	// a troll's size does not change it
	EXPECT_NEAR(BoundingRadius(60, 0.0f), 6.0);	// skeleton, default size
	EXPECT_NEAR(BoundingRadius(18, 20.0f), 24.0);	// giant
	EXPECT_NEAR(BoundingRadius(49, 20.0f), 39.0);	// lava dragon: fixed size 32.5
	EXPECT_NEAR(BoundingRadius(184, 20.0f), 37.92);
	EXPECT_NEAR(MeleeRange(5.0f, 5.0f), 16.0);	// two players: floor 14 + 2
	EXPECT_NEAR(MeleeRange(5.0f, 24.0f), 23.75);	// player and giant
	EXPECT_NEAR(MeleeRange(5.0f, 39.0f), 35.0);	// player and Nagafen
	EXPECT_NEAR(MeleeRange(60.0f, 60.0f), 75.0);	// cap

	// Death: no loss up to level 5, level% of the level's exp below 25, a quarter from 25; halved, x 0.9
	EXPECT_EQ(DeathExpLoss(5, 40000), 0);
	EXPECT_EQ(DeathExpLoss(6, 54900), 1482);		// human warrior: 54900 x 6% / 2 x 0.9
	EXPECT_EQ(DeathExpLoss(20, 924300), 83187);
	EXPECT_EQ(DeathExpLoss(30, 2193300), 246745);
	EXPECT_EQ(DeathExpLoss(60, 100000000), 6000000);	// cap

	// Casting: 95 without adjustment, 98 with a maxed specialization
	EXPECT_EQ(CastSuccessChance(12, 10, 0, 50, 150, 5, 0), 95);
	EXPECT_EQ(CastSuccessChance(12, 10, 0, 50, 150, 5, 200), 98);
	// with an adjustment: skill 100 + 5 x (18 - 9) + 150/10 - 5 - 20 = 135 -> 95
	EXPECT_EQ(CastSuccessChance(12, 10, 20, 100, 150, 5, 0), 95);
	// a level 49 spell at skill 150: 150 + 5 x (18 - 48) + 20 - 10 - 30 = -20 -> 5
	EXPECT_EQ(CastSuccessChance(12, 49, 30, 150, 200, 10, 0), 5);
	// skill 235, level 39 spell, adjustment 30: 235 - 105 + 20 - 0 - 30 = 120 -> 95
	EXPECT_EQ(CastSuccessChance(6, 39, 30, 235, 200, 0, 0), 95);
	// skill 200, level 49 spell, adjustment 25: 200 - 150 + 20 - 10 - 25 = 35, + 50 spec / 10 + 1 = 41
	EXPECT_EQ(CastSuccessChance(6, 49, 25, 200, 200, 10, 50), 41);
	// level 56+ spells ignore the adjustment: 235 - 160 + 25 - 0 = 100 -> 95
	EXPECT_EQ(CastSuccessChance(12, 60, 40, 235, 255, 0, 0), 95);

	EXPECT_EQ(GroupExpBonusPercent(1), 0);
	EXPECT_EQ(GroupExpBonusPercent(2), 2);
	EXPECT_EQ(GroupExpBonusPercent(6), 10);
	EXPECT_EQ(FizzleManaCost(100, 2000), 40);
	EXPECT_EQ(FizzleManaCost(400, 800), 100);	// capped at an eighth of the pool

	// natural regen per tick
	EXPECT_EQ(ClientHPRegen(1, false, false, false, false), 1);
	EXPECT_EQ(ClientHPRegen(1, true, false, false, false), 2);
	EXPECT_EQ(ClientHPRegen(20, true, false, false, false), 3);
	EXPECT_EQ(ClientHPRegen(50, true, false, false, false), 4);
	EXPECT_EQ(ClientHPRegen(60, true, false, false, false), 7);	// 4 + 51, 56, 60
	EXPECT_EQ(ClientHPRegen(60, false, false, true, false), 3);	// famished: level bonuses only
	EXPECT_EQ(ClientHPRegen(55, false, true, false, false), 3);	// monk feigning above 50: 1 + 1 + 51
	EXPECT_EQ(ClientHPRegen(10, true, false, false, true), 4);	// troll sitting: 2 x 2
	EXPECT_EQ(ClientHPRegen(60, true, false, false, true), 18);	// (7 + 2) x 2
	EXPECT_EQ(ClientManaRegen(false, false, false, 200), 1);
	EXPECT_EQ(ClientManaRegen(true, false, false, 0), 2);	// no Meditate
	EXPECT_EQ(ClientManaRegen(true, false, true, 100), 2);	// bards cannot meditate
	EXPECT_EQ(ClientManaRegen(true, false, false, 1), 3);
	EXPECT_EQ(ClientManaRegen(true, false, false, 235), 19);	// 4 + 235 / 15
	EXPECT_EQ(ClientManaRegen(true, true, false, 235), 0);

	// buff durations, from the client's formulas: the spell's own duration is only a cap
	EXPECT_EQ(SpellBuffTics(3, 360, 9), 270);	// Spirit of Wolf when a druid or shaman gets it: 27 min
	EXPECT_EQ(SpellBuffTics(3, 360, 12), 360);
	EXPECT_EQ(SpellBuffTics(9, 110, 16), 42);	// Quickness
	EXPECT_EQ(SpellBuffTics(9, 110, 60), 110);
	EXPECT_EQ(SpellBuffTics(10, 0, 12), 46);	// Charm: no cap
	EXPECT_EQ(SpellBuffTics(1, 9, 14), 7);		// Stinging Swarm
	EXPECT_EQ(SpellBuffTics(1, 0, 1), 1);
	EXPECT_EQ(SpellBuffTics(2, 8, 4), 7);		// Root
	EXPECT_EQ(SpellBuffTics(2, 0, 1), 6);
	EXPECT_EQ(SpellBuffTics(4, 4, 60), 4);
	EXPECT_EQ(SpellBuffTics(5, 0, 60), 2);
	EXPECT_EQ(SpellBuffTics(6, 0, 14), 9);		// Walking Sleep
	EXPECT_EQ(SpellBuffTics(7, 4, 4), 4);		// Mesmerize
	EXPECT_EQ(SpellBuffTics(8, 3, 1), 3);		// Yaulp
	EXPECT_EQ(SpellBuffTics(11, 0, 1), 120);
	EXPECT_EQ(SpellBuffTics(12, 0, 3), 1);
	EXPECT_EQ(SpellBuffTics(50, 0, 60), -1);
	EXPECT_EQ(SpellBuffTics(0, 0, 60), 0);

	// spell effects: |base| + level bonus, capped by |max|, sign of base
	EXPECT_EQ(SpellEffectValue(100, -170, 220, 39, 0, false), -170);
	EXPECT_EQ(SpellEffectValue(102, -170, 220, 39, 0, false), -209);	// Gravity Flux
	EXPECT_EQ(SpellEffectValue(102, -170, 220, 60, 0, false), -220);
	EXPECT_EQ(SpellEffectValue(3, 10, 0, 20, 0, false), 70);
	EXPECT_EQ(SpellEffectValue(101, -1, -15, 20, 0, false), -11);		// Berserker Strength's agility loss
	EXPECT_EQ(SpellEffectValue(101, -1, -15, 60, 0, false), -15);
	EXPECT_EQ(SpellEffectValue(110, 16, 0, 24, 0, false), 20);		// Cannibalize
	EXPECT_EQ(SpellEffectValue(119, 1, 7, 29, 0, false), 4);			// Clarity
	EXPECT_EQ(SpellEffectValue(121, 109, 115, 12, 0, false), 113);		// Burnout
	EXPECT_EQ(SpellEffectValue(111, 27, 55, 16, 0, false), 27);		// Rune I
	EXPECT_EQ(SpellEffectValue(111, 27, 55, 20, 0, false), 51);
	EXPECT_EQ(SpellEffectValue(112, 71, 118, 29, 0, false), 111);
	EXPECT_EQ(SpellEffectValue(113, 168, 230, 39, 0, false), 218);
	EXPECT_EQ(SpellEffectValue(114, 305, 394, 49, 0, false), 380);
	EXPECT_EQ(SpellEffectValue(115, 34, 73, 14, 0, false), 34);		// Symbol of Transal
	EXPECT_EQ(SpellEffectValue(115, 34, 73, 20, 0, false), 69);
	EXPECT_EQ(SpellEffectValue(116, 94, 158, 29, 0, false), 144);		// Ryltan
	EXPECT_EQ(SpellEffectValue(117, 224, 307, 39, 0, false), 289);		// Pinzarn
	EXPECT_EQ(SpellEffectValue(118, 406, 525, 49, 0, false), 506);		// Naltron
	EXPECT_EQ(SpellEffectValue(118, 406, 525, 60, 0, false), 525);
	EXPECT_EQ(SpellEffectValue(107, 20, 0, 60, 0, false), 20);		// Reckless Strength: 1 less per tick
	EXPECT_EQ(SpellEffectValue(107, 20, 0, 60, 30, false), -10);
	EXPECT_EQ(SpellEffectValue(122, 1, 0, 51, 3, false), -35);		// Splurt: 12 more damage per tick
	EXPECT_EQ(SpellEffectValue(109, 90, 0, 20, 0, true), 85);		// Drowsy: a 15% slow at 20
	EXPECT_EQ(RootBreakChance(30, 30), 55);
	EXPECT_EQ(RootBreakChance(35, 30), 50);
	EXPECT_EQ(RootBreakChance(30, 35), 60);
	EXPECT_EQ(RootBreakChance(60, 10), 10);
	EXPECT_EQ(SpellFormulaDecays(122), true);
	EXPECT_EQ(SpellFormulaDecays(121), false);

	// effects of weapons: per minute, whatever the speed; the off hand half of it
	EXPECT_NEAR(ProcChance(0, 60000, 0), 0.25);
	EXPECT_NEAR(ProcChance(255, 30000, 0), 1.0);
	EXPECT_NEAR(ProcChance(255, 3000, 0), 0.1);	// 20 swings a minute: 2
	EXPECT_NEAR(ProcChance(400, 3000, 0), 0.1);
	EXPECT_NEAR(ProcChance(75, 3000, 0), 0.0382353);
	EXPECT_NEAR(ProcChance(255, 3000, 50), 0.1);	// it swings one time in two
	EXPECT_NEAR(ProcChance(255, 3000, 100), 0.05);
	EXPECT_NEAR(ProcChance(255, 60000, 0), 1.0);

	// merchant prices
	EXPECT_NEAR(MerchantPriceMultiplier(115, false, false), 1.05);	// the floor
	EXPECT_NEAR(MerchantPriceMultiplier(200, false, false), 1.05);
	EXPECT_NEAR(MerchantPriceMultiplier(104, true, false), 1.05);	// amiable: 11 charisma more
	EXPECT_NEAR(MerchantPriceMultiplier(76, false, false), 1.0 / (1 - 39 * 0.004));	// 1.185
	EXPECT_NEAR(MerchantPriceMultiplier(70, false, false), 1.25);
	EXPECT_NEAR(MerchantPriceMultiplier(40, false, false), 1.0 + 80 / 220.0);	// a troll: 1.364
	EXPECT_NEAR(MerchantPriceMultiplier(70, false, true), 1.4);
	EXPECT_NEAR(MerchantPriceMultiplier(100, false, true), 100.0 / (100 - 45 / 2.8));	// 1.19
	EXPECT_NEAR(MerchantPriceMultiplier(40, false, true), 1.0 + 103.574 / 196.434);	// 1.527

	// training: (skill - 10)^3 x multiplier x 0.01 copper
	EXPECT_EQ(TrainingCost(10, 1.25f), 0);
	EXPECT_EQ(TrainingCost(11, 1.25f), 0);		// 0.0125 copper
	EXPECT_EQ(TrainingCost(60, 10.0f), 12499);	// what the real client showed: 12 platinum, 4 gold
	EXPECT_EQ(TrainingCost(60, 1.25f), 1562);
	EXPECT_EQ(TrainingCost(200, 1.05f), 72019);	// 72 platinum for a point at 200

	if (failures == 0)
		printf("combat_test: all tests passed\n");
	return failures == 0 ? 0 : 1;
}
