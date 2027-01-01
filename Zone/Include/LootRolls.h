// What a monster carries when it spawns: the rolls behind Database::AddLootTableToNPC. No database here, tested in tests/loot_test.cpp.
//
// A loot table has lists (loot drops). The server goes through each list `multiplier` times, and each time with `probability` percent.
// Going through a list:
//   droplimit 0 and mindrop 0  each item for itself: `chance` percent, `multiplier` times.
//   otherwise                  at most `droplimit` items, drawn by weight (their `chance`). The first `mindrop` always come. Each of the
//                              others comes only if one item at least would have come for itself: 1 - product of (1 - chance).
//                              An item drawn comes again, `multiplier` - 1 times, with `chance` percent.
// 1 and 1, the default of the table, is "one item of the list by weight": the lists of 2008 are made for that.
// The fields and what they mean are those of the Quarm database, where the odds come from (sql/patches/044).
#ifndef LOOTROLLS_H
#define LOOTROLLS_H

#include <vector>
#include <cstddef>

struct LootRow
{
	double	chance;		// percent, or weight when the list is drawn from
	int		multiplier;
	LootRow(double chance, int multiplier = 1) : chance(chance), multiplier(multiplier < 1 ? 1 : multiplier) {}
};

inline bool LootDrawn(int droplimit, int mindrop) { return droplimit > 0 || mindrop > 0; }

inline double LootPercent(double percent) { return percent <= 0 ? 0 : percent >= 100 ? 1 : percent / 100.0; }

// The sum of the weights, and the odds that one item at least comes when each rolls for itself.
inline double LootWeight(const std::vector<LootRow>& rows, double* any)
{
	double weight = 0, none = 1;
	for (size_t i = 0; i < rows.size(); i++) {
		if (rows[i].chance > 0)
			weight += rows[i].chance;
		none *= 1 - LootPercent(rows[i].chance);
	}
	*any = 1 - none;
	return weight;
}

// Goes through a list once: the positions of the items that come, one entry for each. `roll` gives a number from 0 to 1, 1 excluded.
template <class Roll>
std::vector<size_t> RollLootList(const std::vector<LootRow>& rows, int droplimit, int mindrop, Roll& roll)
{
	std::vector<size_t> got;
	if (!LootDrawn(droplimit, mindrop)) {
		for (size_t i = 0; i < rows.size(); i++)
			for (int k = 0; k < rows[i].multiplier; k++)
				if (roll() < LootPercent(rows[i].chance))
					got.push_back(i);
		return got;
	}
	double any, weight = LootWeight(rows, &any);
	if (weight <= 0)
		return got;
	for (int draw = 0; draw < (droplimit > mindrop ? droplimit : mindrop); draw++) {
		if (draw >= mindrop && roll() >= any)
			continue;
		double at = roll() * weight;
		size_t i = 0, last = 0;
		for (; i < rows.size(); i++) {
			if (rows[i].chance <= 0)
				continue;
			last = i;
			if (at < rows[i].chance)
				break;
			at -= rows[i].chance;
		}
		if (i == rows.size())	// the sum of the weights, rounded
			i = last;
		got.push_back(i);
		for (int k = 1; k < rows[i].multiplier; k++)
			if (roll() < LootPercent(rows[i].chance))
				got.push_back(i);
	}
	return got;
}

// The odds that a kill gives this item of the list at least once (#lootchance).
inline double LootOdds(const std::vector<LootRow>& rows, size_t item, int droplimit, int mindrop, double probability, int multiplier)
{
	double without = 1;	// going through the list once does not give it
	if (!LootDrawn(droplimit, mindrop)) {
		for (int k = 0; k < rows[item].multiplier; k++)
			without *= 1 - LootPercent(rows[item].chance);
	}
	else {
		double any, weight = LootWeight(rows, &any);
		double share = weight > 0 && rows[item].chance > 0 ? rows[item].chance / weight : 0;
		for (int draw = 0; draw < (droplimit > mindrop ? droplimit : mindrop); draw++)
			without *= 1 - (draw < mindrop ? share : any * share);
	}
	double never = 1;
	for (int i = 0; i < multiplier; i++)
		never *= 1 - LootPercent(probability) * (1 - without);
	return 1 - never;
}

// The coin of a monster, in copper: between mincash and maxcash. avgcoin, when it lies between them, is the average: most monsters of
// "1 to 500 copper" give some 25.
template <class Roll>
int RollCoin(int mincash, int maxcash, int avgcoin, Roll& roll)
{
	if (maxcash <= 0 || mincash > maxcash)
		return 0;
	int low = mincash, high = maxcash;
	if (avgcoin > mincash && avgcoin < maxcash) {
		if (roll() < (double) (avgcoin - mincash) / (maxcash - mincash))
			low = avgcoin;
		else
			high = avgcoin;
	}
	return low + (int) (roll() * ((double) high - low + 1));
}

#endif
