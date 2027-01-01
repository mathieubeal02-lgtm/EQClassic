// What a monster carries when it spawns (Zone/Include/LootRolls.h).
#include "../Zone/Include/LootRolls.h"
#include <cmath>
#include <cstdio>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); failures++; } } while (0)

// The same numbers on every machine.
struct Dice
{
	unsigned long long state;
	Dice() : state(20270101) {}
	double operator()()
	{
		state = (state * 1103515245ULL + 12345ULL) & 0x7fffffffULL;
		return (double) state / 2147483648.0;
	}
};

struct Fixed	// always the same roll
{
	double value;
	Fixed(double value) : value(value) {}
	double operator()() { return value; }
};

static const int TRIES = 200000;
static bool Near(double a, double b, double by = .006) { return std::fabs(a - b) < by; }

// How many of each item one passage gives, on average.
static std::vector<double> Average(const std::vector<LootRow>& rows, int droplimit, int mindrop, size_t* most = 0)
{
	Dice dice;
	std::vector<double> n(rows.size(), 0);
	if (most)
		*most = 0;
	for (int t = 0; t < TRIES; t++) {
		std::vector<size_t> got = RollLootList(rows, droplimit, mindrop, dice);
		for (size_t i = 0; i < got.size(); i++)
			n[got[i]] += 1.0 / TRIES;
		if (most && got.size() > *most)
			*most = got.size();
	}
	return n;
}

int main()
{
	size_t most;
	std::vector<LootRow> belt;		// an orc centurion of Crushbone: belt 25 %, scalp 19.151 %
	belt.push_back(LootRow(25));
	belt.push_back(LootRow(19.151));

	// each for itself: both can come
	std::vector<double> n = Average(belt, 0, 0, &most);
	CHECK(Near(n[0], .25));
	CHECK(Near(n[1], .19151));
	CHECK(most == 2);

	// the lists of 2008, 1 and 1: always one, by weight
	n = Average(belt, 1, 1, &most);
	CHECK(Near(n[0], 25 / 44.151));
	CHECK(Near(n[0] + n[1], 1, .0001));
	CHECK(most == 1);

	// at most one, and maybe none
	n = Average(belt, 1, 0, &most);
	double any = 1 - .75 * (1 - .19151);
	CHECK(Near(n[0], any * 25 / 44.151));
	CHECK(Near(n[0] + n[1], any));
	CHECK(most == 1);

	// one for sure, and maybe a second
	n = Average(belt, 2, 1, &most);
	CHECK(Near(n[0] + n[1], 1 + any));
	CHECK(most == 2);
	// mindrop above droplimit: mindrop holds
	n = Average(belt, 1, 3, &most);
	CHECK(Near(n[0] + n[1], 3, .0001));

	// an item that can come four times
	std::vector<LootRow> silk;
	silk.push_back(LootRow(60, 4));
	n = Average(silk, 0, 0, &most);
	CHECK(Near(n[0], 2.4, .012));
	CHECK(most == 4);
	n = Average(silk, 1, 1, &most);
	CHECK(Near(n[0], 1 + 3 * .6, .012));

	// nothing to give
	std::vector<LootRow> none;
	CHECK(Average(none, 0, 0).empty());
	CHECK(Average(none, 1, 1).empty());
	none.push_back(LootRow(0));
	CHECK(Average(none, 1, 1)[0] == 0);
	CHECK(Average(none, 0, 0)[0] == 0);
	// a row without weight among others is never drawn, whatever the roll
	none.push_back(LootRow(30));
	none.push_back(LootRow(0));
	Fixed high(.9999999999999999), low(0);
	CHECK(RollLootList(none, 1, 1, high) == std::vector<size_t>(1, 1));
	CHECK(RollLootList(none, 1, 1, low) == std::vector<size_t>(1, 1));
	CHECK(RollLootList(belt, 1, 1, high) == std::vector<size_t>(1, 1));
	// 100 % always comes
	std::vector<LootRow> sure;
	sure.push_back(LootRow(100));
	CHECK(RollLootList(sure, 0, 0, high).size() == 1);
	CHECK(RollLootList(sure, 1, 0, high).size() == 1);

	// #lootchance: what a kill gives
	CHECK(Near(LootOdds(belt, 0, 0, 0, 100, 1), .25, 1e-9));
	CHECK(Near(LootOdds(belt, 0, 1, 1, 31, 1), .31 * 25 / 44.151, 1e-9));
	CHECK(Near(LootOdds(belt, 0, 1, 0, 100, 1), any * 25 / 44.151, 1e-9));
	CHECK(Near(LootOdds(sure, 0, 1, 1, 50, 2), .75, 1e-9));
	CHECK(Near(LootOdds(silk, 0, 0, 0, 100, 1), 1 - .4 * .4 * .4 * .4, 1e-9));
	CHECK(LootOdds(none, 0, 1, 1, 100, 1) == 0);

	// coin
	Dice dice;
	double sum = 0;
	int least = 1 << 30, top = 0;
	for (int t = 0; t < TRIES; t++) {
		int c = RollCoin(1, 500, 25, dice);
		sum += c;
		least = c < least ? c : least;
		top = c > top ? c : top;
	}
	CHECK(Near(sum / TRIES, 25, .5));
	CHECK(least == 1 && top > 480 && top <= 500);
	CHECK(RollCoin(1000, 505000, 0, low) == 1000);
	CHECK(RollCoin(1000, 505000, 0, high) == 505000);	// more than rand() goes to on Windows
	CHECK(RollCoin(7, 7, 0, high) == 7);
	CHECK(RollCoin(0, 0, 0, high) == 0);
	CHECK(RollCoin(10, 5, 0, high) == 0);
	CHECK(RollCoin(0, 1, 600, high) == 1);		// an average outside of the range says nothing
	printf(failures ? "%d failed\n" : "loot: all passed\n", failures);
	return failures ? 1 : 0;
}
