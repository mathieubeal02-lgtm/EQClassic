// What a bot buys to fill its empty worn slots (eqbot hunt, trips to town).
#ifndef EQBOT_SHOPPING_H
#define EQBOT_SHOPPING_H

#include <cstddef>
#include <set>
#include <vector>

// Something a merchant sells and we can wear: its place in the shop, its item number, what it costs us (copper) and
// the worn slots it fits, one bit each.
struct Offer { int shopSlot, item, cost; unsigned slots; };

// The slots worth buying for, in this order: a weapon, then what covers most.
static const int kBuyOrder[] = { 13, 17, 18, 2, 7, 19, 12, 8, 6, 20, 9, 10, 5, 3 };

inline int EmptyBuySlots(const std::set<int>& worn)
{
	int n = 0;
	for (size_t i = 0; i < sizeof(kBuyOrder) / sizeof(kBuyOrder[0]); i++)
		n += !worn.count(kBuyOrder[i]);
	return n;
}

// The next purchase: for the first empty slot something here fits, the dearest piece within its share of the purse
// (half of it for the weapon, a third for a piece of armor: the tunic and the leggings before a bracelet).
// Returns the index of the offer and sets `slot`, or -1.
inline int PickOffer(const std::vector<Offer>& offers, const std::set<int>& worn, int purse, int& slot)
{
	for (size_t i = 0; i < sizeof(kBuyOrder) / sizeof(kBuyOrder[0]); i++)
	{
		if (worn.count(kBuyOrder[i]))
			continue;
		int share = kBuyOrder[i] == 13 ? purse / 2 : purse / 3, best = -1;
		for (size_t k = 0; k < offers.size(); k++)
			if ((offers[k].slots & (1u << kBuyOrder[i])) && offers[k].cost > 0 && offers[k].cost <= share &&
			    (best < 0 || offers[k].cost > offers[best].cost))
				best = (int)k;
		if (best >= 0)
		{
			slot = kBuyOrder[i];
			return best;
		}
	}
	return -1;
}

#endif
