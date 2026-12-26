// What a bot buys to fill its empty worn slots (eqbot hunt, trips to town).
#ifndef EQBOT_SHOPPING_H
#define EQBOT_SHOPPING_H

#include <cstddef>
#include <set>
#include <string>
#include <vector>

// Something a merchant sells and we can wear: its place in the shop, its item number, what it costs us (copper) and
// the worn slots it fits, one bit each; what it is worth in the main hand.
struct Offer { int shopSlot, item, cost; unsigned slots; float power = 0; };

// A weapon's damage per 10 seconds of swings, from the item's bytes: damage at 191, delay (tenths of a second) at 190. 0 for
// what is no weapon, and for those of both hands (types 1, 4, 35): the other hand holds something.
inline float WeaponPower(const unsigned char* it, size_t size)
{
	if (size < 195 || (signed char)it[191] <= 0 || !it[190] || it[194] == 1 || it[194] == 4 || it[194] == 35)
		return 0;
	return it[191] * 100.0f / it[190];
}

// Worth a look at the weapon sellers: ours is a beginner's (club 14, rusty spear 13; fine steel 21), and we have the money.
inline bool WantsWeapon(float power, int purse)
{
	return power < 19 && purse >= 6400;
}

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
// Bare hands: nine tenths for a weapon, and nothing else before it when saveForWeapon (LivesByWeapon).
// Returns the index of the offer and sets `slot`, or -1.
inline int PickOffer(const std::vector<Offer>& offers, const std::set<int>& worn, int purse, int& slot, bool saveForWeapon = false)
{
	saveForWeapon = saveForWeapon && !worn.count(13);
	for (size_t i = 0; i < sizeof(kBuyOrder) / sizeof(kBuyOrder[0]); i++)
	{
		if (worn.count(kBuyOrder[i]))
			continue;
		if (saveForWeapon && kBuyOrder[i] != 13)
			return -1;
		int share = kBuyOrder[i] != 13 ? purse / 3 : saveForWeapon ? purse / 10 * 9 : purse / 2, best = -1;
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

// The best weapon to replace the one we hold: a quarter better at least, half of the purse at most. Its index, or -1.
inline int PickUpgrade(const std::vector<Offer>& offers, float power, int purse)
{
	int best = -1;
	for (size_t k = 0; k < offers.size(); k++)
		if ((offers[k].slots & (1u << 13)) && offers[k].cost > 0 && offers[k].cost <= purse / 2 && offers[k].power >= power * 1.25f &&
		    offers[k].power > 0 && (best < 0 || offers[k].power > offers[best].power))
			best = (int)k;
	return best;
}

// Is that merchant of the list one for our class? "Sneed_Galliway" for everyone, "Kragie_Rolana/cleric+paladin" for these two.
inline bool ForClass(const std::string& merchant, const std::string& cls)
{
	size_t at = merchant.find('/');
	return at == std::string::npos || ("+" + merchant.substr(at + 1) + "+").find("+" + cls + "+") != std::string::npos;
}

#endif
