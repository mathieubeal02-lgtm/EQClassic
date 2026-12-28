// Who gets which starting item (Common/Include/StartingItems.h).
#include "StartingItems.h"
#include <cstdio>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); failures++; } } while (0)

int main()
{
	// for everybody: bread, milk, the weapon of the class
	CHECK(StartingItemFits(0, "", 207, "qeynos"));
	CHECK(StartingItemFits(0, "", 203, "grobb"));
	// a cleric of Karana gets the letter of the priests of Karana, not that of the other temples
	CHECK(StartingItemFits(207, "", 207, "qeynos"));
	CHECK(!StartingItemFits(212, "", 207, "qeynos"));
	CHECK(!StartingItemFits(201, "", 207, "qeynos"));
	// a wizard without a god: the city decides, whichever of its zones the client names
	CHECK(StartingItemFits(-201, "qeynos", 396, "qeynos"));
	CHECK(!StartingItemFits(-206, "freeport", 396, "qeynos"));
	CHECK(StartingItemFits(-206, "freeport", 396, "freportw"));
	CHECK(StartingItemFits(-206, "freeport", 396, "freporte"));
	CHECK(!StartingItemFits(-201, "qeynos", 396, "freportw"));
	// the followers of Bertoxxulous are called under Qeynos, not to the guild above
	CHECK(!StartingItemFits(-201, "qeynos", 201, "qcat"));
	CHECK(StartingItemFits(201, "", 201, "qcat"));
	// half-elves: Surefall Glade counts as Qeynos, Kelethin is another choice
	CHECK(StartingItemFits(0, "qeynos", 215, "qrg"));
	CHECK(!StartingItemFits(0, "kelethin", 215, "qrg"));
	CHECK(StartingItemFits(0, "kelethin", 215, "gfaydark"));
	// a zone we do not know gives no city's letter
	CHECK(!StartingItemFits(0, "qeynos", 396, ""));
	CHECK(!StartingItemFits(0, "qeynos", 396, "poknowledge"));
	printf(failures ? "%d failed\n" : "starting items: all passed\n", failures);
	return failures ? 1 : 0;
}
