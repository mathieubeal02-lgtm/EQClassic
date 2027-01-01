
#include <cstdio>
#include <iostream>
#include <cstdlib>

#include "database.h"
#include "config.h"
#include "LootRolls.h"

using namespace std;

// From 0 to 1, 1 excluded, in steps of a thousand-millionth: rand() alone has 32768 values on Windows, too few for an item at 0.02%
// or for the coin of a dragon.
static double LootDice()
{
	return ((rand() & 0x7fff) * 32768.0 + (rand() & 0x7fff)) / 1073741824.0;
}

// Queries the loottable: adds item & coin to the npc
void Database::AddLootTableToNPC(int32 loottable_id, ItemList* itemlist, int32* copper, int32* silver, int32* gold, int32* plat, int8 EquipmentList[], int32 EquipmentColorList[]) {
	char errbuf[MYSQL_ERRMSG_SIZE];
    char *query = 0;
    MYSQL_RES *result;
    MYSQL_ROW row;

	*copper = 0;
	*silver = 0;
	*gold = 0;
	*plat = 0;
	if (RunQuery(query, MakeAnyLenString(&query, "SELECT id, mincash, maxcash, avgcoin FROM loottable WHERE id=%i", loottable_id), errbuf, &result)) {
		safe_delete(query);
		if (mysql_num_rows(result) == 1) {
			row = mysql_fetch_row(result);
			int mincash = atoi(row[1]), maxcash = atoi(row[2]);
			if (mincash > maxcash)
				cerr << "Error in loottable #" << row[0] << ": mincash > maxcash" << endl;
			int32 cash = RollCoin(mincash, maxcash, atoi(row[3]), LootDice);
			*plat = cash / 1000;
			*gold = cash / 100 % 10;
			*silver = cash / 10 % 10;
			*copper = cash % 10;
		}
		else {
			mysql_free_result(result);
			return;
		}
		mysql_free_result(result);
	}
	else
	{
		cerr << "Error in AddLootTableToNPC get coin query '" << query << "' " << errbuf << endl;
		safe_delete(query);
		return;
	}

	if (RunQuery(query, MakeAnyLenString(&query, "SELECT lootdrop_id, multiplier, probability, droplimit, mindrop FROM loottable_entries WHERE loottable_id=%i", loottable_id), errbuf, &result)) {
		safe_delete_array(query);
		while ((row = mysql_fetch_row(result))) {
			int multiplier = atoi(row[1]), passes = 0;
			double probability = atof(row[2]);
			for (int i = 0; i < multiplier; i++)
				if (LootDice() < LootPercent(probability))
					passes++;
			if (passes)
				AddLootDropToNPC(atoi(row[0]), passes, atoi(row[3]), atoi(row[4]), itemlist, EquipmentList, EquipmentColorList);
		}
		mysql_free_result(result);
	}
	else {
		cerr << "Error in AddLootTableToNPC get items query '" << query << "' " << errbuf << endl;
		safe_delete_array(query);
		return;
	}

	return;
}

// The odds behind AddLootTableToNPC, for #lootchance: how the lists of the table are rolled (LootRolls.h), and for each item the odds
// that a kill gives one at least.
void Database::DescribeLootTable(int32 loottable_id, std::vector<std::string>& lines)
{
	char errbuf[MYSQL_ERRMSG_SIZE];
	char *query = 0;
	MYSQL_RES *result;
	MYSQL_ROW row;
	char line[256];
	if (RunQuery(query, MakeAnyLenString(&query, "SELECT mincash, maxcash, avgcoin FROM loottable WHERE id=%i", loottable_id), errbuf, &result)) {
		safe_delete_array(query);
		if ((row = mysql_fetch_row(result))) {
			if (atoi(row[2]) > atoi(row[0]) && atoi(row[2]) < atoi(row[1]))
				snprintf(line, sizeof(line), "loot table %u: coin %s to %s copper, %s on average", loottable_id, row[0], row[1], row[2]);
			else
				snprintf(line, sizeof(line), "loot table %u: coin %s to %s copper", loottable_id, row[0], row[1]);
			lines.push_back(line);
		}
		mysql_free_result(result);
	}
	else
		safe_delete_array(query);
	if (!RunQuery(query, MakeAnyLenString(&query, "SELECT lootdrop_id, multiplier, probability, droplimit, mindrop FROM loottable_entries WHERE loottable_id=%i", loottable_id), errbuf, &result)) {
		safe_delete_array(query);
		return;
	}
	safe_delete_array(query);
	while ((row = mysql_fetch_row(result))) {
		int dropId = atoi(row[0]), multiplier = atoi(row[1]), droplimit = atoi(row[3]), mindrop = atoi(row[4]);
		double probability = atof(row[2]);
		if (!LootDrawn(droplimit, mindrop))
			snprintf(line, sizeof(line), "drop %i: %i roll(s) at %g%%, each item for itself", dropId, multiplier, probability);
		else if (droplimit > mindrop)
			snprintf(line, sizeof(line), "drop %i: %i roll(s) at %g%%, %i to %i of the list", dropId, multiplier, probability, mindrop, droplimit);
		else
			snprintf(line, sizeof(line), "drop %i: %i roll(s) at %g%%, %i of the list", dropId, multiplier, probability, mindrop);
		lines.push_back(line);
		MYSQL_RES *items;
		if (!RunQuery(query, MakeAnyLenString(&query, "SELECT item_id, chance, multiplier FROM lootdrop_entries WHERE lootdrop_id=%i ORDER BY chance DESC", dropId), errbuf, &items)) {
			safe_delete_array(query);
			continue;
		}
		safe_delete_array(query);
		std::vector<int> ids;
		std::vector<LootRow> rows;
		MYSQL_ROW entry;
		while ((entry = mysql_fetch_row(items))) {
			ids.push_back(atoi(entry[0]));
			rows.push_back(LootRow(atof(entry[1]), atoi(entry[2])));
		}
		mysql_free_result(items);
		for (size_t i = 0; i < ids.size(); i++) {
			Item_Struct* item = GetItem(ids[i]);
			snprintf(line, sizeof(line), "  %i %s: %.2f%% a kill", ids[i], item ? item->name : "(not loaded: never drops)",
				LootOdds(rows, i, droplimit, mindrop, probability, multiplier) * 100.0);
			lines.push_back(line);
		}
	}
	mysql_free_result(result);
}

// An item on the monster: in its loot, and in its hands or on its body for those who look.
static void AddLootItemToNPC(Item_Struct* dbitem, int charges, ItemList* itemlist, int8 EquipmentList[], int32 EquipmentColorList[])
{
	ServerLootItem_Struct* item = new ServerLootItem_Struct;
	item->item_nr = dbitem->item_nr;
	item->charges = charges;
	// lootdrop_entries.item_charges is 1 for most items: one with charges that is not a stack
	// (wand, potion, clicky) drops with all of them (Harakiri, Jan 2017)
	if (dbitem->common.stackable != 1 && dbitem->common.charges > item->charges)
		item->charges = dbitem->common.charges;
	if (dbitem->common.stackable == 1 && item->charges < 1)
		item->charges = 1;
	//Yeahlight: Rip the bitmask apart and seperate it into slots
	int16 slots[22] = {0};
	int itemSlots = dbitem->equipableSlots;
	int16 counter = 0;
	int16 slotToUse = 0;
	//Yeahlight: Keep iterating until we shift all the bits off the end
	while(itemSlots > 0)
	{
		if(itemSlots % 2)
			slots[counter] = 1;
		itemSlots = itemSlots >> 1;
		counter++;
		//Yeahlight: Zone freeze debug
		if(ZONE_FREEZE_DEBUG && rand()%ZONE_FREEZE_DEBUG == 1)
			EQC_FREEZE_DEBUG(__LINE__, __FILE__);
	}
	//Yeahlight: Item fits in primary
	if(slots[13])
	{
		if(strlen(dbitem->idfile) >= 3)
			EquipmentList[7] = (int8) atoi(&dbitem->idfile[2]);
		else
			EquipmentList[7] = 0;
		slotToUse = 7;
	}
	//Yeahlight: Item fits in secondary
	else if(slots[14])
	{
		if(strlen(dbitem->idfile) >= 3)
			EquipmentList[8] = (int8) atoi(&dbitem->idfile[2]);
		else
			EquipmentList[8] = 0;
		slotToUse = 8;
	}
	//Yeahlight: Item fits on head
	else if(slots[2])
	{
		EquipmentList[0] = dbitem->common.material;
		EquipmentColorList[0] = dbitem->common.color;
		slotToUse = 0;
	}
	//Yeahlight: Item fits on chest
	else if(slots[17])
	{
		EquipmentList[1] = dbitem->common.material;
		EquipmentColorList[1] = dbitem->common.color;
		slotToUse = 1;
	}
	//Yeahlight: Item fits on arms
	else if(slots[7])
	{
		EquipmentList[2] = dbitem->common.material;
		EquipmentColorList[2] = dbitem->common.color;
		slotToUse = 2;
	}
	//Yeahlight: Item fits on wrist
	else if(slots[10])
	{
		EquipmentList[3] = dbitem->common.material;
		EquipmentColorList[3] = dbitem->common.color;
		slotToUse = 3;
	}
	//Yeahlight: Item fits on hands
	else if(slots[12])
	{
		EquipmentList[4] = dbitem->common.material;
		EquipmentColorList[4] = dbitem->common.color;
		slotToUse = 4;
	}
	//Yeahlight: Item fits on legs
	else if(slots[18])
	{
		EquipmentList[5] = dbitem->common.material;
		EquipmentColorList[5] = dbitem->common.color;
		slotToUse = 5;
	}
	//Yeahlight: Item fits on feet
	else if(slots[19])
	{
		EquipmentList[6] = dbitem->common.material;
		EquipmentColorList[6] = dbitem->common.color;
		slotToUse = 6;
	}
	item->equipSlot = slotToUse;
	(*itemlist).Append(item);
}

// Called by AddLootTableToNPC: goes through a list `passes` times.
void Database::AddLootDropToNPC(int32 lootdrop_id, int passes, int droplimit, int mindrop, ItemList* itemlist, int8 EquipmentList[], int32 EquipmentColorList[]) {
	char errbuf[MYSQL_ERRMSG_SIZE];
	char *query = 0;
	MYSQL_RES *result;
	MYSQL_ROW row;

	if (!RunQuery(query, MakeAnyLenString(&query, "SELECT item_id, item_charges, chance, multiplier FROM lootdrop_entries WHERE lootdrop_id=%i", lootdrop_id), errbuf, &result)) {
		cerr << "Error in AddLootDropToNPC query '" << query << "' " << errbuf << endl;
		safe_delete_array(query);
		return;
	}
	safe_delete_array(query);
	std::vector<int> ids, charges;
	std::vector<LootRow> rows;
	while ((row = mysql_fetch_row(result))) {
		ids.push_back(atoi(row[0]));
		charges.push_back(atoi(row[1]));
		rows.push_back(LootRow(atof(row[2]), atoi(row[3])));
	}
	mysql_free_result(result);

	for (int pass = 0; pass < passes; pass++) {
		std::vector<size_t> got = RollLootList(rows, droplimit, mindrop, LootDice);
		for (size_t i = 0; i < got.size(); i++) {
			Item_Struct* dbitem = GetItem(ids[got[i]]);
			if (dbitem == 0)
				cerr << "Error in AddLootDropToNPC: dbitem=0, item#=" << ids[got[i]] << ", lootdrop_id=" << lootdrop_id << endl;
			else
				AddLootItemToNPC(dbitem, charges[got[i]], itemlist, EquipmentList, EquipmentColorList);
		}
	}
}
