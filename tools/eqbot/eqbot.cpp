// eqbot: headless EverQuest Trilogy test client for the EQClassic servers.
//
//   eqbot login  <login-host> <user> <password> [port]
//   eqbot create <login-host> <user> <password> <character>
//   eqbot play   <login-host> <user> <password> <character>
//   eqbot walk   <login-host> <user> <password> <character> <waypoints file> [seconds]
//   eqbot hunt   <login-host> <user> <password> <character> [seconds]
//
// login:  the login server handshake the real client does, checking every answer:
//         LoginInfo (DES-encrypted credentials) -> SessionId, LoginBanner, ServerList,
//         RequestServerStatus -> SendServerStatus, SessionKey -> session key, AllFinish.
// create: login, world, and character creation from a packet captured from the real client
//         (no-op when the character exists).
// play:   login, world, enter world, then the zone handshake up to "Enterzone complete", and a
//         clean disconnect.
// walk, hunt: player bots (tools/botd, docs/bots-design.md), one decision line per action.
// Exit code 0 when every step succeeded. Output is one line per step, for CI logs.
// EQBOT_VERBOSE=1 lists the zone packets, EQBOT_RAW=1 dumps every datagram received, EQBOT_NETDEBUG=1
// prints the protocol layer's resends and drops and, when the zone goes silent, the last 6000 datagrams.
// EQBOT_STAY=<seconds> keeps `play` in the zone and checks the height of moving mobs.
// EQBOT_MOVE=<units> makes `play` step that far along x, then drop the link without camping.
// EQBOT_CLASS=warrior|cleric|paladin|ranger|druid|monk|rogue|wizard makes `create` build a human of that class (or, with
// EQBOT_RACE=halfelf, a half-elf) instead of a troll shaman; EQBOT_DEITY=201 and EQBOT_ZONE=qcat, another god and another
// first zone than those of the people of Qeynos.
// EQBOT_INVITE=Name,Name makes a hunter lead a group (invites them); EQBOT_ROLE=member makes it
// never pull: it joins whoever invites it, follows, assists, heals (cleric) or nukes (wizard).
#include <openssl/des.h>
#include <stdint.h>
#include <zlib.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "EqSession.h"
#include "BotMap.h"
#include "Character.h"
#include "Prey.h"
#include "Shopping.h"
#include "Spells.h"

using namespace EqBot;

namespace
{
	// Login opcodes (LS/Login/login_opcodes.h)
	const int16 kLoginInfo = 0x0100;
	const int16 kFatalError = 0x0200;
	const int16 kSessionId = 0x0400;
	const int16 kAllFinish = 0x0500;
	const int16 kServerList = 0x4600;
	const int16 kSessionKey = 0x4700;
	const int16 kRequestServerStatus = 0x4800;
	const int16 kSendServerStatus = 0x4A00;
	const int16 kLoginBanner = 0x5200;

	const int TIMEOUT_MS = 5000;

	long NowMs()
	{
		timeval tv;
		gettimeofday(&tv, 0);
		return tv.tv_sec * 1000L + tv.tv_usec / 1000;
	}
	int failures = 0;

	void Step(bool ok, const char* name, const std::string& detail)
	{
		printf("[%s] %-22s %s\n", ok ? " OK " : "FAIL", name, detail.c_str());
		fflush(stdout);
		if (!ok)
			failures++;
	}

	// The Trilogy client encrypts {username[20], password[20]} with single DES in CBC mode, the key
	// doubling as IV (LS/Login/EQCrypto.cpp).
	void EncryptCredentials(const std::string& user, const std::string& pass, unsigned char out[40])
	{
		DES_cblock key = { 19, 217, 19, 109, 208, 52, 21, 251 };
		unsigned char plain[40];
		memset(plain, 0, sizeof(plain));
		strncpy((char*)plain, user.c_str(), 19);
		strncpy((char*)plain + 20, pass.c_str(), 19);
		DES_key_schedule schedule;
		DES_set_key_unchecked(&key, &schedule);
		DES_cblock iv;
		memcpy(iv, key, sizeof(iv));
		DES_ncbc_encrypt(plain, out, 40, &schedule, &iv, DES_ENCRYPT);
	}

	// NUL-terminated strings found in a buffer (server list entries are name / IP strings).
	std::vector<std::string> Strings(const unsigned char* data, size_t size, size_t minlen = 3)
	{
		std::vector<std::string> out;
		std::string cur;
		for (size_t i = 0; i < size; i++)
		{
			if (data[i] >= 32 && data[i] < 127)
				cur += (char)data[i];
			else
			{
				if (cur.size() >= minlen)
					out.push_back(cur);
				cur.clear();
			}
		}
		if (cur.size() >= minlen)
			out.push_back(cur);
		return out;
	}

	// Text of a FatalError among `packets` (e.g. "Error 1018: You currently have an active
	// character..."), or "" when there is none.
	std::string FatalText(const std::vector<Packet*>& packets)
	{
		for (size_t i = 0; i < packets.size(); i++)
		{
			if (packets[i]->opcode != kFatalError)
				continue;
			std::vector<std::string> parts = Strings(packets[i]->pBuffer, packets[i]->size);
			std::string text;
			for (size_t j = 0; j < parts.size(); j++)
				text += (j ? " " : "") + parts[j];
			return "FatalError: " + text;
		}
		return "";
	}

	int Login(const std::string& host, int port, const std::string& user, const std::string& pass,
	          std::string* outAccount = 0, std::string* outKey = 0, std::string* outWorld = 0)
	{
		int before = failures;	// this login's failures only: a bot refused once ("active character") tries again
		EqSession s;
		if (!s.Open(host, port))
		{
			Step(false, "connect", "cannot resolve " + host);
			return 1;
		}
		Step(true, "connect", s.Peer());

		// 1. Credentials
		unsigned char info[41];
		EncryptCredentials(user, pass, info);
		info[40] = 0;	// "server you last logged out of": none
		s.Send(kLoginInfo, info, sizeof(info));
		std::vector<Packet*> others;
		Packet* p = s.WaitFor(kSessionId, TIMEOUT_MS, &others);
		if (!p)
		{
			std::string why = FatalText(others);
			Step(false, "login", why.empty() ? "no answer" : why);
			DeleteAll(others);
			return 1;
		}
		std::vector<std::string> sid = Strings(p->pBuffer, p->size, 1);
		Step(true, "login", "session id '" + (sid.empty() ? std::string() : sid[0]) + "'");
		if (outAccount && !sid.empty())
			*outAccount = sid[0];
		delete p;
		DeleteAll(others);

		// 2. Banner (optional on the server side, so not a failure when absent)
		s.Send(kLoginBanner, 0, 0);
		p = s.WaitFor(kLoginBanner, 2000);
		if (p)
		{
			std::vector<std::string> b = Strings(p->pBuffer, p->size);
			Step(true, "banner", b.empty() ? "(empty)" : b[0]);
			delete p;
		}
		else
		{
			printf("[ -- ] %-22s %s\n", "banner", "none");
		}

		// 3. Server list
		unsigned char listreq[5] = { 0, 0, 0, 0, 0 };
		s.Send(kServerList, listreq, sizeof(listreq));
		p = s.WaitFor(kServerList, TIMEOUT_MS);
		if (!p || p->size < 4)
		{
			Step(false, "server list", p ? "too short" : "no answer");
			delete p;
			return 1;
		}
		int count = p->pBuffer[0];
		std::vector<std::string> strs = Strings(p->pBuffer + 4, p->size - 4);
		std::string servers, ip;
		for (size_t i = 0; i < strs.size(); i++)
		{
			servers += (i ? ", " : "") + strs[i];
			// the first dotted quad after a server name is its world address
			if (ip.empty() && strs[i].find('.') != std::string::npos && strs[i].find_first_not_of("0123456789.") == std::string::npos)
				ip = strs[i];
		}
		char buf[64];
		snprintf(buf, sizeof(buf), "%d server(s): ", count);
		Step(count > 0 && !ip.empty(), "server list", buf + servers);
		delete p;
		if (ip.empty())
			return 1;

		// 4. Status of the chosen world, then its session key
		std::vector<unsigned char> ipz(ip.begin(), ip.end());
		ipz.push_back(0);
		ipz.push_back(0);
		s.Send(kRequestServerStatus, ipz.data(), ipz.size());
		p = s.WaitFor(kSendServerStatus, TIMEOUT_MS, &others);
		std::string fatal = FatalText(others);
		DeleteAll(others);
		if (!p)
		{
			// The login server refuses here when the account is still marked in game.
			Step(false, "server status", fatal.empty() ? "no answer" : fatal);
			return 1;
		}
		Step(true, "server status", "world " + ip + " up");
		delete p;

		s.Send(kSessionKey, ipz.data(), ipz.size());
		p = s.WaitFor(kSessionKey, TIMEOUT_MS);
		std::string key;
		if (p && p->size > 1)
			key = std::string((const char*)p->pBuffer + 1, strnlen((const char*)p->pBuffer + 1, p->size - 1));
		Step(!key.empty(), "session key", key.empty() ? "none" : "'" + key + "' for world " + ip);
		delete p;

		s.Send(kAllFinish, 0, 0);
		s.Poll(300);
		if (outKey)
			*outKey = key;
		if (outWorld)
			*outWorld = ip;
		return failures > before ? 1 : 0;
	}

	// World and zone opcodes (Common/Include/eq_opcodes.h)
	const int16 kSendLoginInfo = 0x5818;
	const int16 kSendCharInfo = 0x4720;
	const int16 kEnterWorld = 0x0180;
	const int16 kZoneServerInfo = 0x0480;
	const int16 kZoneUnavail = 0x0580;
	const int16 kSetDataRate = 0xe821;
	const int16 kZoneEntry = 0x2a20;
	const int16 kPlayerProfile = 0x2d20;	// deflated + encrypted, so small on the wire
	const int16 kZoneRequest3 = 0x5d20;	// client -> zone, step 3
	const int16 kZoneRequest4 = 0x0a20;	// client -> zone, step 4 (zone header request)
	const int16 kZoneDone = 0xd820;		// zone -> client after step 4, client -> zone as step 5
	const int WORLD_PORT = 9000;

	const int16 kCharacterCreate = 0x4920;	// PlayerProfile_Struct without its checksum
	const int16 kNameApproval = 0x8b20;		// reserves the name; also World's "creation failed" answer

	// Real client packet, see charcreate_template.inc.
	const unsigned char kCharCreateTemplate[] = {
#include "charcreate_template.inc"
	};

	// Names in a character list (CharacterSelect_Struct starts with char name[10][30]).
	std::vector<std::string> CharacterNames(const Packet* p)
	{
		std::vector<std::string> names;
		for (int i = 0; i < 10 && (size_t)(i + 1) * 30 <= (size_t)p->size; i++)
		{
			std::string n((const char*)p->pBuffer + i * 30, strnlen((const char*)p->pBuffer + i * 30, 30));
			if (!n.empty() && n != "<none>")
				names.push_back(n);
		}
		return names;
	}

	std::string Join(const std::vector<std::string>& v)
	{
		std::string s;
		for (size_t i = 0; i < v.size(); i++)
			s += (i ? ", " : "") + v[i];
		return s.empty() ? "(empty)" : s;
	}

	// Login server, then world: returns the character names, or false on failure.
	// The login server's session ticket of each account: changing zones, a client goes back to World with
	// it (no new login), as the real client does.
	struct WorldTicket { std::string account, key, world; };
	std::map<std::string, WorldTicket> worldTickets;
	bool reuseWorldTicket = false;	// set while zoning

	bool EnterWorldServer(EqSession& w, const std::string& host, const std::string& user, const std::string& pass,
	                      std::vector<std::string>* names)
	{
		std::string account, key, world;
		if (reuseWorldTicket && worldTickets.count(user))
		{
			account = worldTickets[user].account;
			key = worldTickets[user].key;
			world = worldTickets[user].world;
			Step(true, "world ticket", "kept from the login: " + account);
		}
		else
		{
			if (Login(host, 5999, user, pass, &account, &key, &world) != 0)
				return false;
			worldTickets[user] = WorldTicket{ account, key, world };
		}
		w.Open(world, WORLD_PORT);
		std::vector<unsigned char> li(account.begin(), account.end());
		li.push_back(0);
		li.insert(li.end(), key.begin(), key.end());
		li.push_back(0);
		li.resize(li.size() + 16, 0);
		w.Send(kSendLoginInfo, li.data(), li.size());
		Packet* p = w.WaitFor(kSendCharInfo, TIMEOUT_MS);
		if (!p)
		{
			Step(false, "world login", "no character list from " + w.Peer());
			return false;
		}
		*names = CharacterNames(p);
		delete p;
		return true;
	}

	// Creates `charname` on the account from the captured client packet, unless it exists.
	int Create(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname)
	{
		EqSession w;
		std::vector<std::string> names;
		if (!EnterWorldServer(w, host, user, pass, &names))
			return 1;
		for (size_t i = 0; i < names.size(); i++)
			if (names[i] == charname)
			{
				Step(true, "character list", Join(names) + " (already there)");
				w.Disconnect();
				return failures ? 1 : 0;
			}
		Step(true, "character list", Join(names));

		// The client first has the name approved: World reserves a character_ row, which creation
		// then fills. NameApproval_Struct: char name[30], then race at 32 and class at 36 (only
		// logged by World; the template is a troll shaman, race 9 class 10).
		unsigned char approval[40];
		memset(approval, 0, sizeof(approval));
		strncpy((char*)approval, charname.c_str(), 29);
		// The template is a troll shaman. EQBOT_CLASS (and EQBOT_RACE) makes somebody welcome in Qeynos: Character.h.
		std::string cls = getenv("EQBOT_CLASS") ? getenv("EQBOT_CLASS") : "", people = getenv("EQBOT_RACE") ? getenv("EQBOT_RACE") : "human";
		int race = 9, klass = 10;
		const BotClass* born = 0;
		if (!cls.empty())
		{
			born = FindBotClass(cls);
			const BotRace* r = FindBotRace(people);
			if (!born || !r || !MayBe(*r, *born)) { Step(false, "class", people + " " + cls + ": not one we can make (Character.h)"); return 1; }
			race = r->id; klass = born->id;
		}
		approval[32] = race;
		approval[36] = klass;
		w.Send(kNameApproval, approval, sizeof(approval));
		Packet* p = w.WaitFor(kNameApproval, TIMEOUT_MS);
		bool approved = p && p->size >= 1 && p->pBuffer[0] == 1;
		Step(approved, "name approval", p ? (approved ? charname : "name refused") : "no answer");
		delete p;
		if (!approved)
			return 1;

		std::vector<unsigned char> cc(kCharCreateTemplate, kCharCreateTemplate + sizeof(kCharCreateTemplate));
		strncpy((char*)cc.data(), charname.c_str(), 29);
		if (born)
		{
			// the template is the profile without its 4-byte checksum: gender at 50, race at 52, class at 54, face at 68, stats
			// at 119, the first zone at 2420, deity at 4152
			int gender, face;
			Looks(charname, gender, face);
			cc[50] = gender;
			cc[52] = race;
			cc[54] = klass;
			cc[68] = face;
			StartingStats(*FindBotRace(people), *born, &cc[119]);
			int deity = getenv("EQBOT_DEITY") ? atoi(getenv("EQBOT_DEITY")) : born->deity;
			cc[4152] = deity & 0xff;
			cc[4153] = deity >> 8;
			memset(&cc[2420], 0, 15);
			strncpy((char*)&cc[2420], getenv("EQBOT_ZONE") ? getenv("EQBOT_ZONE") : "qeynos", 14);
		}
		w.Send(kCharacterCreate, cc.data(), cc.size());
		std::vector<Packet*> others;
		p = w.WaitFor(kSendCharInfo, 10000, &others);
		bool refused = false;
		for (size_t i = 0; i < others.size(); i++)
			refused = refused || others[i]->opcode == kNameApproval;
		DeleteAll(others);
		bool ok = false;
		if (p)
		{
			names = CharacterNames(p);
			for (size_t i = 0; i < names.size(); i++)
				ok = ok || names[i] == charname;
		}
		Step(ok, "create character", p ? Join(names) : refused ? "refused by World" : "no answer");
		delete p;
		w.Disconnect();
		return failures ? 1 : 0;
	}

	// A player's pace as the client draws it: it moves a player model about 4.64 units a second for each
	// point of anim_type (twice what it does for an NPC; EQMacEmu sends 7 for a running client and moves
	// it 32.5 units a second). Any other pair makes the watching client run ahead of the positions we
	// send and snap back at each update.
	const float kRunSpeed = 32.5f;		// units a second
	const unsigned char kRunAnim = 7;
	unsigned char AnimForSpeed(float speed) { int a = (int)(speed / 4.64f + 0.5f); return (unsigned char)(a < 1 ? 1 : a > 127 ? 127 : a); }

	const int16 kMobUpdate = 0xa120;	// SpawnPositionUpdates_Struct: int32 count, then 15-byte updates

	// Stays `seconds` in the zone and reports, per mob, how its height moved between position
	// updates: a walking NPC that jumps tens of units up and down is landing on roofs.
	void WatchMobs(EqSession& z, int seconds)
	{
		struct Track { int updates; float minZ, maxZ, lastZ, maxJump; };
		std::map<int, Track> mobs;
		long end = NowMs() + seconds * 1000L;
		while (NowMs() < end)
		{
			std::vector<Packet*> got = z.Poll(500);
			for (size_t i = 0; i < got.size(); i++)
			{
				Packet* p = got[i];
				if (getenv("EQBOT_VERBOSE") && p->opcode != kMobUpdate)
					printf("       stay <- 0x%04x %4d bytes  %s\n", (unsigned)(unsigned short)p->opcode, (int)p->size, HexDump(p->pBuffer, p->size, 48).c_str());
				if (p->opcode != kMobUpdate || p->size < 4)
					continue;
				int n = p->pBuffer[0] | (p->pBuffer[1] << 8);
				for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
				{
					const unsigned char* u = p->pBuffer + 4 + k * 15;
					int id = u[0] | (u[1] << 8);
					float zz = (short)(u[9] | (u[10] << 8)) / 10.0f;	// NPC z is sent x10
					if (getenv("EQBOT_TRACE") && (atoi(getenv("EQBOT_TRACE")) == id || atoi(getenv("EQBOT_TRACE")) < 0))	// -1: every mob
						printf("       trace %d: x %d y %d z %.1f t %ld\n", id, (short)(u[7] | (u[8] << 8)), (short)(u[5] | (u[6] << 8)), zz, NowMs());
					Track& t = mobs[id];
					if (t.updates == 0)
					{
						t.minZ = t.maxZ = t.lastZ = zz;
						t.maxJump = 0;
					}
					float jump = zz > t.lastZ ? zz - t.lastZ : t.lastZ - zz;
					if (jump > t.maxJump)
						t.maxJump = jump;
					if (zz < t.minZ) t.minZ = zz;
					if (zz > t.maxZ) t.maxZ = zz;
					t.lastZ = zz;
					t.updates++;
				}
			}
			DeleteAll(got);
		}
		int jumpy = 0;
		for (std::map<int, Track>::iterator it = mobs.begin(); it != mobs.end(); ++it)
		{
			const Track& t = it->second;
			if (t.updates < 2)
				continue;
			printf("       mob %5d  %3d updates  z %7.1f .. %7.1f  largest step %6.1f\n", it->first, t.updates, t.minZ, t.maxZ, t.maxJump);
			if (t.maxJump > 20)
				jumpy++;
		}
		char b[96];
		snprintf(b, sizeof(b), "%d moving mob(s), %d with a height jump over 20 units", (int)mobs.size(), jumpy);
		Step(jumpy == 0, "mob heights", b);
	}

	// What the zone handshake gave: the zone's name, the player profile and the spawn packets, as
	// received (still deflated and encrypted).
	struct ZoneState
	{
		std::string zone;
		std::vector<unsigned char> profile;
		std::vector<std::vector<unsigned char> > spawnPackets;
		// NPCs spawned one by one during the zone-in (a zone that just booted for us)
		std::vector<std::vector<unsigned char> > newSpawnPackets;
		int myId;	// our spawn id (OP_SpawnAppearance type 16 at zone-in)
		std::vector<unsigned char> inventory;	// OP_CPlayerItems (0xf621): int16 count, deflated {opcode, Item_Struct}[]
		std::map<int, std::string> groundItems;	// on the ground (OP_DropItem, Object_Struct): drop id -> model
		ZoneState() : myId(0) {}
	};

	// Keeps the spawn packets of a batch: lists, and single NPCs (NewSpawn, 0x4921).
	void KeepSpawnPackets(ZoneState& st, const std::vector<Packet*>& got)
	{
		for (size_t i = 0; i < got.size(); i++)
		{
			std::vector<unsigned char> d(got[i]->pBuffer, got[i]->pBuffer + got[i]->size);
			if (got[i]->opcode == 0x6121)
				st.spawnPackets.push_back(d);
			else if (got[i]->opcode == 0x4921 && got[i]->size >= 168)
				st.newSpawnPackets.push_back(d);
			else if (got[i]->opcode == (int16)0xf520 && got[i]->size >= 12 && (d[4] | (d[5] << 8)) == 16)
				st.myId = d[8] | (d[9] << 8);
			else if (got[i]->opcode == (int16)0xf621)
				st.inventory = d;
			else if (got[i]->opcode == 0x3520 && got[i]->size >= 72 && (d[8] | (d[9] << 8)) != 17005)	// 17005: a crafting station
				st.groundItems[d[12] | (d[13] << 8)] = std::string((const char*)&d[56], strnlen((const char*)&d[56], 16));
		}
	}

	const int16 kZoneSpawns = 0x6121;	// NewSpawn_Struct[], deflated + encrypted

	// login -> world -> character select -> enter world -> zone handshake. Leaves `z` open in the zone.
	bool EnterZone(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	               EqSession& z, ZoneState& st)
	{
		EqSession w;
		std::vector<std::string> names;
		if (!EnterWorldServer(w, host, user, pass, &names))
			return false;
		bool found = false;
		for (size_t i = 0; i < names.size(); i++)
			found = found || names[i] == charname;
		Step(found, "character list", Join(names));
		if (!found)
			return false;
		std::vector<Packet*> others;
		Packet* p;

		char name30[30];
		memset(name30, 0, sizeof(name30));
		strncpy(name30, charname.c_str(), sizeof(name30) - 1);
		w.Send(kEnterWorld, name30, sizeof(name30));
		p = w.WaitFor(kZoneServerInfo, 90000, &others);
		bool unavail = false;
		for (size_t i = 0; i < others.size(); i++)
			if (others[i]->opcode == kZoneUnavail)
				unavail = true;
		DeleteAll(others);
		if (!p || p->size < 130)
		{
			Step(false, "enter world", unavail ? "zone unavailable" : "no zone server info");
			delete p;
			return false;
		}
		std::string zip((const char*)p->pBuffer, strnlen((const char*)p->pBuffer, 75));
		std::string zname((const char*)p->pBuffer + 75, strnlen((const char*)p->pBuffer + 75, 53));
		int zport = (p->pBuffer[128] << 8) | p->pBuffer[129];
		char zb[128];
		snprintf(zb, sizeof(zb), "%s at %s:%d", zname.c_str(), zip.c_str(), zport);
		Step(true, "enter world", zb);
		delete p;

		// ---- zone ----
		st.zone = zname;
		z.Open(zip, zport);
		float rate = 5.0f;
		z.Send(kSetDataRate, &rate, sizeof(rate));
		unsigned char entry[36];
		memset(entry, 0, sizeof(entry));
		strncpy((char*)entry + 4, charname.c_str(), 30);
		z.Send(kZoneEntry, entry, sizeof(entry));
		// The zone answers with the player profile (deflated and encrypted), then weather and
		// spell gems. Position updates of nearby mobs may come first.
		std::vector<Packet*> got;
		long t0 = NowMs();
		p = z.WaitFor(kPlayerProfile, 30000, &got);
		long profileMs = NowMs() - t0;
		std::vector<Packet*> more = z.Poll(1000);
		got.insert(got.end(), more.begin(), more.end());
		int dupProfiles = 0;
		for (size_t i = 0; i < got.size(); i++)
		{
			if (got[i]->opcode == kPlayerProfile)
				dupProfiles++;
			if (getenv("EQBOT_VERBOSE"))
				printf("       zone -> 0x%04x %d bytes\n", (unsigned)(unsigned short)got[i]->opcode, (int)got[i]->size);
		}
		char gb[128];
		if (p)
			snprintf(gb, sizeof(gb), "player profile %d bytes after %ld ms, %d other packets", (int)p->size, profileMs, (int)got.size());
		// A second profile means the zone resent its packets: our acks did not reach it.
		Step(p != 0 && dupProfiles == 0, "zone entry", !p ? "no player profile" : dupProfiles ? "player profile resent by the zone" : gb);
		if (p)
			st.profile.assign(p->pBuffer, p->pBuffer + p->size);
		delete p;
		KeepSpawnPackets(st, got);	// the inventory comes right after the profile
		DeleteAll(got);

		z.Send(kZoneRequest3, name30, sizeof(name30));
		{
			std::vector<Packet*> early = z.Poll(1000);
			for (size_t i = 0; i < early.size(); i++)
			{
				if (getenv("EQBOT_VERBOSE"))
					printf("       step3 -> 0x%04x %d bytes\n", (unsigned)(unsigned short)early[i]->opcode, (int)early[i]->size);
			}
			KeepSpawnPackets(st, early);
			DeleteAll(early);
		}
		z.Send(kZoneRequest4, 0, 0);
		p = z.WaitFor(kZoneDone, 20000, &others);
		int spawns = (int)others.size();
		KeepSpawnPackets(st, others);
		DeleteAll(others);
		snprintf(gb, sizeof(gb), "zone header + %d spawn/door/object packets", spawns);
		Step(p != 0, "zone data", p ? gb : "no answer");
		delete p;
		z.Send(kZoneDone, 0, 0);
		// The spawn list may come after the handshake (a zone that just booted is slow): keep collecting
		// until 1.5 s pass without a new spawn packet, 8 s at most.
		long until = NowMs() + 8000, quietSince = NowMs();
		size_t known = st.spawnPackets.size();
		while (NowMs() < until && (st.spawnPackets.empty() || NowMs() - quietSince < 1500))
		{
			if (st.spawnPackets.size() != known)
			{
				known = st.spawnPackets.size();
				quietSince = NowMs();
			}
			std::vector<Packet*> late = z.Poll(200);
			for (size_t i = 0; i < late.size(); i++)
			{
				if (getenv("EQBOT_VERBOSE"))
					printf("       late -> 0x%04x %d bytes\n", (unsigned)(unsigned short)late[i]->opcode, (int)late[i]->size);
			}
			KeepSpawnPackets(st, late);
			DeleteAll(late);
		}
		Step(true, "in zone", charname + " in " + zname);
		return true;
	}

	std::vector<unsigned char> DecodeProfile(std::vector<unsigned char> d);	// below
	std::map<int, std::vector<unsigned char> > InventoryItems(const std::vector<unsigned char>& d);	// below: slot -> Item_Struct

	int Play(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname)
	{
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		float meX = 0, meY = 0, meZ = 0;
		if (pp.size() >= 2420) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); memcpy(&meZ, &pp[2416], 4); }
		char gb[96];
		snprintf(gb, sizeof(gb), "%.0f,%.0f,%.0f", meX, meY, meZ);
		Step(pp.size() >= 2420, "position", gb);
		// what the client is given (an item the servers do not know is in the profile and never gets here)
		std::map<int, std::vector<unsigned char> > carried = InventoryItems(st.inventory);
		std::string packs;
		for (std::map<int, std::vector<unsigned char> >::iterator it = carried.begin(); it != carried.end(); ++it)
		{
			if (getenv("EQBOT_VERBOSE"))
				printf("       item %5d  slot %4d  model %-6.6s  %.35s\n", it->second[130] | (it->second[131] << 8), it->first, (const char*)&it->second[95], (const char*)&it->second[0]);
			if (it->first >= 22 && it->first <= 29)
				packs += (packs.empty() ? "" : " ") + std::to_string(it->second[130] | (it->second[131] << 8));
		}
		Step(true, "packs", packs);
		if (getenv("EQBOT_STAY"))
			WatchMobs(z, atoi(getenv("EQBOT_STAY")));
		// EQBOT_MOVE=<units>: steps that far along x, then drops the link without camping (the zone
		// must still save where we are: ci-e2e.sh plays again and compares)
		if (getenv("EQBOT_MOVE") && st.myId)
		{
			float to = meX + (float)atof(getenv("EQBOT_MOVE"));
			for (int i = 1; i <= 10; i++)
			{
				unsigned char u[15];
				memset(u, 0, sizeof(u));
				// rounded as printed (a fear leaves the zone's position between whole units)
				short y = (short)lroundf(meY), x = (short)lroundf(meX + (to - meX) * i / 10), zz = (short)lroundf(meZ * 10);
				u[0] = st.myId & 0xff; u[1] = st.myId >> 8;
				memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
				u[11] = (i & 1) ? 1 : 2;
				z.Send((int16)0xf320, u, sizeof(u));	// kClientUpdate, below
				std::vector<Packet*> got = z.Poll(200);
				DeleteAll(got);
			}
			snprintf(gb, sizeof(gb), "to %.0f,%.0f,%.0f, then link dropped", to, meY, meZ);
			Step(true, "moved", gb);
		}
		z.Disconnect();
		return failures ? 1 : 0;
	}


	// ---- test: in-zone scenarios ----

	const int16 kChannelMessage = 0x0721;	// ChannelMessage_Struct: 70-byte header (language at 64, channel at 66), then the text
	const int16 kSpecialMesg = 0x8021;		// SpecialMesg_Struct: int32 type, then the text
	const int16 kSummonedItem = 0x7821;		// Item_Struct: item_nr at 130
	const int16 kMoveItem = 0x2c21;			// MoveItem_Struct: from, to, number_in_stack (uint32 each)
	const int16 kClientTarget = 0x6221;		// ClientTarget_Struct: int16 target, int16 unused
	const int16 kClientUpdate = 0xf320;		// SpawnPositionUpdate_Struct (15 bytes)
	const int16 kAutoAttack = 0x5121;		// uint32: 1 on, 0 off
	const int16 kDeath = 0x4a20;			// Death_Struct: spawn id, killer id, ..., attack skill at 14
	const int16 kAction = 0x5820;			// Action_Struct: a hit (target, source, type = attack skill, damage)
	const int SaySlot = 8;					// MessageChannel_SAY
	const uint32_t kCursor = 0, kDestroy = 0xFFFFFFFF;

	uint32_t Rotr(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

	// The heading byte (0-255) that faces a target, by the zone's own test (Mob::CanNotSeeTarget:
	// x inverted, heading turned by 90 degrees): the one with the smallest angle to it.
	uint8_t HeadingTowards(float x, float y, float tx, float ty)
	{
		uint8_t best = 0;
		float bestAngle = 1e9f;
		for (int h = 0; h < 256; h++)
		{
			float heading = (float)(int8_t)h * 360.0f / 256.0f;
			heading = heading < 270 ? heading + 90 : heading - 270;
			heading = heading * 3.1415f / 180.0f;
			float px = -x, py = y;
			float vx = 10.0f * cosf(heading), vy = 10.0f * sinf(heading);
			float mx = -tx - px, my = ty - py;
			float len = sqrtf(mx * mx + my * my);
			if (len < 0.01f)
				return 0;
			float angle = acosf((vx * mx + vy * my) / (10.0f * len));
			if (angle < bestAngle)
			{
				bestAngle = angle;
				best = (uint8_t)h;
			}
		}
		return best;
	}

	// Undoes the servers' packet encryption (Common/Source/packet_functions.cpp): each word was
	// rotated, offset and chained with the previous one, after swapping word 0 with the middle word.
	void Decrypt(std::vector<unsigned char>& d, uint32_t crypt, uint32_t offset, int rot1, int rot2, bool swapped = true)
	{
		uint32_t* w = (uint32_t*)&d[0];
		size_t words = d.size() / 4;
		for (size_t i = 0; i < words; i++)
		{
			uint32_t t = Rotr(w[i] + crypt, rot2) - offset;
			uint32_t orig = Rotr(t, rot1);
			crypt = crypt + orig - offset;
			w[i] = orig;
		}
		if (swapped && d.size() / 8 < words)
		{
			uint32_t swap = w[0];
			w[0] = w[d.size() / 8];
			w[d.size() / 8] = swap;
		}
	}

	std::vector<unsigned char> Inflate(const std::vector<unsigned char>& in, size_t max)
	{
		std::vector<unsigned char> out(max);
		uLongf len = max;
		if (in.empty() || uncompress(&out[0], &len, &in[0], in.size()) != Z_OK)
			return std::vector<unsigned char>();
		out.resize(len);
		return out;
	}

	// The player profile as the zone keeps it (EncryptProfilePacket + DeflatePacket).
	std::vector<unsigned char> DecodeProfile(std::vector<unsigned char> d)
	{
		if (d.size() < 8)
			return std::vector<unsigned char>();
		Decrypt(d, 0x65e7, 0x37a9, 7, 15);
		return Inflate(d, 20000);
	}

	struct SpawnInfo { int id; std::string name; int npc; int level; int cls; float x, y, z, size; };

	// NewSpawn_Struct[] of the zone's spawn packets (EncryptZoneSpawnPacket + DeflatePacket):
	// 168 bytes each, the Spawn_Struct after a 4-byte placeholder.
	SpawnInfo ParseSpawn(const unsigned char* sp)
	{
		SpawnInfo si;
		si.id = sp[62] | (sp[63] << 8);
		si.name = std::string((const char*)sp + 100, strnlen((const char*)sp + 100, 30));
		si.npc = sp[73];
		si.level = sp[76];
		si.cls = sp[74];
		memcpy(&si.size, sp, 4);	// Spawn_Struct: float size at 0 (0: the race's)
		si.y = (short)(sp[51] | (sp[52] << 8));
		si.x = (short)(sp[53] | (sp[54] << 8));
		// z on the wire: x10 for everyone (Mob::FillSpawnStruct, and Client's own after it); kept in real units here. (Read
		// as x1000 for all but NPCs, a corpse in the depths of Blackburrow was on the ground floor, and out of reach there)
		si.z = (short)(sp[55] | (sp[56] << 8)) / 10.0f;
		return si;
	}

	std::vector<SpawnInfo> DecodeSpawns(const std::vector<std::vector<unsigned char> >& packets);

	const int16 kNewSpawn = 0x4921;	// one NewSpawn_Struct (168 bytes), EncryptSpawnPacket: not deflated, no swap

	// Spawns known in the zone: the list given on entry, then every NPC spawned later (a zone that just
	// booted fills up after the player is in).
	std::vector<SpawnInfo>* g_spawns = 0;

	void AbsorbSpawns(const std::vector<Packet*>& got)
	{
		if (!g_spawns)
			return;
		for (size_t i = 0; i < got.size(); i++)
		{
			if (getenv("EQBOT_VERBOSE") && got[i]->opcode != 0xa120)
				printf("       test <- 0x%04x %d bytes\n", (unsigned)(unsigned short)got[i]->opcode, (int)got[i]->size);
			if (got[i]->opcode == kZoneSpawns)
			{
				// A later spawn list (a zone still loading sends its NPCs this way too).
				std::vector<std::vector<unsigned char> > one(1, std::vector<unsigned char>(got[i]->pBuffer, got[i]->pBuffer + got[i]->size));
				std::vector<SpawnInfo> more = DecodeSpawns(one);
				g_spawns->insert(g_spawns->end(), more.begin(), more.end());
				continue;
			}
			if (got[i]->opcode != kNewSpawn || got[i]->size < 168)
				continue;
			std::vector<unsigned char> d(got[i]->pBuffer, got[i]->pBuffer + got[i]->size);
			Decrypt(d, 0, 0x65e7, 9, 13, false);
			g_spawns->push_back(ParseSpawn(&d[4]));
		}
	}

	std::vector<SpawnInfo> DecodeSpawns(const std::vector<std::vector<unsigned char> >& packets)
	{
		std::vector<SpawnInfo> out;
		for (size_t k = 0; k < packets.size(); k++)
		{
			std::vector<unsigned char> d = packets[k];
			if (d.size() < 8)
				continue;
			Decrypt(d, 0, 0x65e7, 9, 13);
			std::vector<unsigned char> raw = Inflate(d, 400000);
			for (size_t o = 0; o + 168 <= raw.size(); o += 168)
			{
				out.push_back(ParseSpawn(&raw[o + 4]));
			}
		}
		return out;
	}

	void Say(EqSession& z, const std::string& me, const std::string& text)
	{
		std::vector<unsigned char> b(70 + text.size() + 1, 0);
		strncpy((char*)&b[32], me.c_str(), 22);
		b[66] = SaySlot;	// chan_num (int16 at 66; language at 64 is 0, common tongue)
		memcpy(&b[70], text.c_str(), text.size());
		z.Send(kChannelMessage, &b[0], b.size());
	}

	void MoveItem(EqSession& z, uint32_t from, uint32_t to)
	{
		uint32_t mi[3] = { from, to, 0 };
		z.Send(kMoveItem, mi, sizeof(mi));
	}

	// Texts of the server's messages (SpecialMesg) and says (ChannelMessage: "sender: text") among packets.
	std::vector<std::string> Texts(const std::vector<Packet*>& got)
	{
		std::vector<std::string> out;
		for (size_t i = 0; i < got.size(); i++)
		{
			const Packet* p = got[i];
			if (p->opcode == kSpecialMesg && p->size > 4)
				out.push_back(std::string((const char*)p->pBuffer + 4, strnlen((const char*)p->pBuffer + 4, p->size - 4)));
			else if (p->opcode == kChannelMessage && p->size > 70)
				out.push_back(std::string((const char*)p->pBuffer + 32, strnlen((const char*)p->pBuffer + 32, 23)) + ": "
					+ std::string((const char*)p->pBuffer + 70, strnlen((const char*)p->pBuffer + 70, p->size - 70)));
		}
		return out;
	}

	// Packets for `ms` (or until `done` says so), all kept.
	template <typename Done>
	std::vector<Packet*> Collect(EqSession& z, int ms, Done done)
	{
		std::vector<Packet*> all;
		long end = NowMs() + ms;
		while (NowMs() < end)
		{
			std::vector<Packet*> got = z.Poll(200);
			AbsorbSpawns(got);
			all.insert(all.end(), got.begin(), got.end());
			if (done(all))
				break;
		}
		return all;
	}

	bool HasText(const std::vector<Packet*>& got, const std::string& part, std::string* found = 0)
	{
		std::vector<std::string> t = Texts(got);
		for (size_t i = 0; i < t.size(); i++)
			if (t[i].find(part) != std::string::npos)
			{
				if (found) *found = t[i];
				return true;
			}
		return false;
	}

	int SummonedItemId(const std::vector<Packet*>& got)
	{
		for (size_t i = 0; i < got.size(); i++)
			if (got[i]->opcode == kSummonedItem && got[i]->size > 132)
				return got[i]->pBuffer[130] | (got[i]->pBuffer[131] << 8);
		return 0;
	}

	std::string LastTexts(const std::vector<Packet*>& got, size_t n = 2)
	{
		std::vector<std::string> t = Texts(got);
		std::string out;
		for (size_t i = t.size() > n ? t.size() - n : 0; i < t.size(); i++)
			out += (out.empty() ? "" : " | ") + t[i];
		return out.empty() ? "no message" : out;
	}

	// eqbot test: in-zone scenarios against the legacy servers, one [ OK ]/[FAIL] line each.
	void Drop(std::vector<Packet*> got) { DeleteAll(got); }

	// The closest merchant; EQBOT_SHOP_NPC=<name prefix> picks one whatever the distance.
	const SpawnInfo* ClosestMerchant(const std::vector<SpawnInfo>& spawns, float meX, float meY)
	{
		const SpawnInfo* merchant = 0;
		float best = 1e30f;
		for (size_t i = 0; i < spawns.size(); i++)
		{
			if (spawns[i].npc != 1 || (spawns[i].cls != 41 && spawns[i].cls != 32))	// Sony's 41; our MERCHANT is 32
				continue;
			if (getenv("EQBOT_SHOP_NPC") && spawns[i].name.compare(0, strlen(getenv("EQBOT_SHOP_NPC")), getenv("EQBOT_SHOP_NPC")) != 0)
				continue;
			float d = (spawns[i].x - meX) * (spawns[i].x - meX) + (spawns[i].y - meY) * (spawns[i].y - meY);
			if (d < best) { best = d; merchant = &spawns[i]; }
		}
		return merchant;
	}

	struct Goods { int slot, item, cost; bool stack; };

	// Goes next to a merchant and opens its shop. False: it did not open.
	bool OpenShop(EqSession& z, const std::string& charname, const SpawnInfo& merchant, std::vector<Goods>& goods)
	{
		uint16_t aim[2] = { (uint16_t)merchant.id, 0 };
		z.Send(kClientTarget, aim, sizeof(aim));
		z.Poll(300);
		Say(z, charname, "#loc");
		std::string where;
		Drop(Collect(z, 5000, [&](const std::vector<Packet*>& g) { return HasText(g, "s Location:", &where); }));
		float mx = merchant.x, my = merchant.y, mz = merchant.z;
		size_t at = where.find("Location:");
		if (at != std::string::npos)
			sscanf(where.c_str() + at + 9, " %f, %f, %f", &mx, &my, &mz);
		unsigned char u[15];
		memset(u, 0, sizeof(u));
		short y = (short)my, x = (short)(mx + 3), zz = (short)((mz + 4) * 10);
		memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
		u[3] = HeadingTowards(x, y, mx, my);
		z.Send(kClientUpdate, u, sizeof(u));
		z.Poll(500);
		// OP_ShopRequest: Merchant_Click_Struct (entity id, player id, 4 bytes, price multiplier)
		unsigned char click[16];
		memset(click, 0, sizeof(click));
		click[0] = merchant.id & 0xff; click[1] = merchant.id >> 8;
		z.Send(0x0b20, click, sizeof(click));
		std::vector<Packet*> shop = Collect(z, 4000, [](const std::vector<Packet*>&) { return false; });
		bool opened = false;
		for (size_t i = 0; i < shop.size(); i++)
		{
			const Packet* p = shop[i];
			if (p->opcode == 0x0b20 && p->size >= 9 && p->pBuffer[8] == 1)
				opened = true;
			if (p->opcode != 0x0c20 || p->size < 5 + 193)
				continue;
			const unsigned char* it = p->pBuffer + 5;
			Goods g;
			g.slot = (short)(it[134] | (it[135] << 8));
			g.item = it[130] | (it[131] << 8);
			g.cost = it[140] | (it[141] << 8) | (it[142] << 16) | (it[143] << 24);
			g.stack = it[187] == 1;
			goods.push_back(g);
		}
		DeleteAll(shop);
		return opened;
	}

	// OP_ShopPlayerBuy: Merchant_Purchase_Struct (npc, player, slot, 2 bytes, quantity at 12, cost at 16)
	void SendBuy(EqSession& z, const SpawnInfo& merchant, int slot, int qty)
	{
		unsigned char buy[20];
		memset(buy, 0, sizeof(buy));
		buy[0] = merchant.id & 0xff; buy[1] = merchant.id >> 8;
		buy[8] = slot & 0xff; buy[9] = slot >> 8;
		buy[12] = (unsigned char)qty;
		z.Send(0x2720, buy, sizeof(buy));
	}

	int Test(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname)
	{
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		const uint16_t kMuffin = 13014;

		// The profile: this character, and a free general slot (22-29) for the item tests.
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		size_t at = std::string(pp.begin(), pp.end()).find(charname);
		int freeSlot = -1;
		if (at != std::string::npos && at >= 4 && at - 4 + 168 + 60 <= pp.size())
		{
			const unsigned char* inv = &pp[at - 4 + 168];	// PlayerProfile_Struct: inventory[30] at 168 (name at 4)
			for (int slot = 29; slot >= 22; slot--)
				if ((inv[slot * 2] | (inv[slot * 2 + 1] << 8)) == 0xFFFF)
					freeSlot = slot;
		}
		char b[160];
		snprintf(b, sizeof(b), "%d bytes, %s, first free general slot %d", (int)pp.size(), at != std::string::npos ? "name found" : "name not found", freeSlot);
		Step(at != std::string::npos && freeSlot >= 0, "profile", b);

		// The spawns: this player among them, and NPCs.
		std::vector<SpawnInfo> spawns = DecodeSpawns(st.spawnPackets);
		for (size_t i = 0; i < st.newSpawnPackets.size(); i++)
		{
			std::vector<unsigned char> d = st.newSpawnPackets[i];
			Decrypt(d, 0, 0x65e7, 9, 13, false);
			spawns.push_back(ParseSpawn(&d[4]));
		}
		g_spawns = &spawns;
		// A zone that just booted spawns its NPCs after the player came in: wait for them.
		std::vector<Packet*> waited = Collect(z, 15000, [&](const std::vector<Packet*>&) {
			for (size_t i = 0; i < spawns.size(); i++) if (spawns[i].npc == 1) return true;
			return false; });
		DeleteAll(waited);
		int npcs = 0, meId = 0;
		for (size_t i = 0; i < spawns.size(); i++)
		{
			if (spawns[i].npc == 1) npcs++;
			if (spawns[i].name == charname) meId = spawns[i].id;
			if (getenv("EQBOT_VERBOSE") && spawns[i].npc != 1)
				printf("       spawn #%d '%s' npc %d level %d at %.0f, %.0f, %.0f\n", spawns[i].id, spawns[i].name.c_str(), spawns[i].npc, spawns[i].level, spawns[i].x, spawns[i].y, spawns[i].z);
		}
		// (The player's own spawn is not in the zone's list: the client builds it from the profile.)
		snprintf(b, sizeof(b), "%d spawns, %d NPCs", (int)spawns.size(), npcs);
		Step(npcs > 0, "spawn list", b);

		// A GM command answers (# commands go through the say channel).
		Say(z, charname, "#loc");
		// A zone that just booted first sends the ~100 NPCs of its bulk phase: at the client's data
		// rate the answer can take well over 10 s to come through.
		std::vector<Packet*> got = Collect(z, 30000, [](const std::vector<Packet*>& g) { return HasText(g, "Location"); });
		std::string text;
		bool located = HasText(got, "Location", &text);
		Step(located, "GM command #loc", located ? text : LastTexts(got));
		DeleteAll(got);

		// #si puts an item on the cursor.
		Say(z, charname, "#clearcursor");
		DeleteAll(got = Collect(z, 1500, [](const std::vector<Packet*>&) { return false; }));
		Say(z, charname, "#si 13014");
		got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0; });
		int item = SummonedItemId(got);
		snprintf(b, sizeof(b), "item %d on the cursor", item);
		Step(item == kMuffin, "summon an item", item ? b : LastTexts(got));
		DeleteAll(got);

		// Put down into a free slot, then #si again: the cursor must be free (fix-cursor-duplicate:
		// the server used to keep a copy of what was put down, and refused to summon).
		if (freeSlot >= 0)
		{
			MoveItem(z, kCursor, (uint32_t)freeSlot);
			DeleteAll(got = Collect(z, 1500, [](const std::vector<Packet*>&) { return false; }));
			Say(z, charname, "#si 13014");
			got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0 || HasText(g, "cursor is not empty"); });
			bool again = SummonedItemId(got) == kMuffin;
			Step(again, "put down, summon again", again ? "the cursor was free again" : LastTexts(got));
			DeleteAll(got);
			// Tidy up: both muffins destroyed.
			MoveItem(z, kCursor, kDestroy);
			z.Poll(500);
			MoveItem(z, (uint32_t)freeSlot, kCursor);
			z.Poll(500);
			MoveItem(z, kCursor, kDestroy);
			DeleteAll(got = Collect(z, 1000, [](const std::vector<Packet*>&) { return false; }));
		}

		// An item lying on the ground (ground_spawns): a click takes it, a second one gets an answer but
		// nothing more (it comes back minutes later).
		if (st.groundItems.empty())
			printf("[ -- ] %-22s %s\n", "ground item", "skipped: nothing on the ground here");
		else
		{
			Say(z, charname, "#clearcursor");
			DeleteAll(got = Collect(z, 1500, [](const std::vector<Packet*>&) { return false; }));
			int drop = st.groundItems.begin()->first;
			auto answered = [&](const std::vector<Packet*>& g) {
				for (size_t i = 0; i < g.size(); i++)
					if (g[i]->opcode == 0x3620 && g[i]->size >= 4 && (g[i]->pBuffer[0] | (g[i]->pBuffer[1] << 8)) == drop)
						return true;
				return false; };
			uint32_t click[2] = { (uint32_t)drop, (uint32_t)(st.myId ? st.myId : meId) };	// ClickObject_Struct
			z.Send(0x3620, click, sizeof(click));
			got = Collect(z, 10000, [&](const std::vector<Packet*>& g) { return answered(g) && SummonedItemId(g) != 0; });
			bool gone = answered(got);
			int took = SummonedItemId(got);
			DeleteAll(got);
			MoveItem(z, kCursor, kDestroy);
			DeleteAll(got = Collect(z, 1000, [](const std::vector<Packet*>&) { return false; }));
			z.Send(0x3620, click, sizeof(click));
			got = Collect(z, 3000, [&](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0; });
			int twice = SummonedItemId(got);
			bool told = answered(got);
			DeleteAll(got);
			snprintf(b, sizeof(b), "%s: item %d taken%s, then %s%s", st.groundItems.begin()->second.c_str(), took,
				gone ? "" : " (still shown)", twice ? "taken again" : "nothing more", told ? "" : " (no answer)");
			Step(took && gone && !twice && told, "ground item", b);
		}

		// Melee with a weapon: its hits must come as slashes, not punches (a paladin's Fiery Avenger read
		// "You punch"). The weapon (EQBOT_WEAPON, default 11050 Fiery Avenger, 2H slashing) goes to the
		// primary hand (slot 13); the bot stands next to a low level NPC and auto-attacks it.
		{
			int weapon = getenv("EQBOT_WEAPON") ? atoi(getenv("EQBOT_WEAPON")) : 11050;
			// The prey: the closest small NPC that stands still. Watch 3 s of position updates first: a
			// walking, flying or swimming one is hit from where it was (\"too far away\").
			std::set<int> moving;
			{
				std::map<int, std::pair<float, float> > seen;
				std::vector<Packet*> watch = Collect(z, 3000, [](const std::vector<Packet*>&) { return false; });
				for (size_t i = 0; i < watch.size(); i++)
				{
					const Packet* p = watch[i];
					if (p->opcode != kMobUpdate || p->size < 4)
						continue;
					int n = p->pBuffer[0] | (p->pBuffer[1] << 8);
					for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
					{
						const unsigned char* m = p->pBuffer + 4 + k * 15;
						int id = m[0] | (m[1] << 8);
						float uy = (short)(m[5] | (m[6] << 8)), ux = (short)(m[7] | (m[8] << 8));
						if (seen.count(id) && (std::fabs(seen[id].first - ux) > 1 || std::fabs(seen[id].second - uy) > 1))
							moving.insert(id);
						seen[id] = std::make_pair(ux, uy);
						for (size_t s2 = 0; s2 < spawns.size(); s2++)
							if (spawns[s2].id == id && (std::fabs(spawns[s2].x - ux) > 2 || std::fabs(spawns[s2].y - uy) > 2))
								moving.insert(id);
					}
				}
				DeleteAll(watch);
			}
			float meX = 0, meY = 0;
			if (pp.size() >= 2416)
			{
				memcpy(&meY, &pp[2408], 4);
				memcpy(&meX, &pp[2412], 4);
			}
			const SpawnInfo* prey = 0;
			float best = 1e30f;
			for (size_t i = 0; i < spawns.size(); i++)
			{
				if (spawns[i].npc != 1 || spawns[i].level > 3 || spawns[i].name.compare(0, 2, "a_") != 0 || moving.count(spawns[i].id))
					continue;
				float d = (spawns[i].x - meX) * (spawns[i].x - meX) + (spawns[i].y - meY) * (spawns[i].y - meY);
				if (d < best)
				{
					best = d;
					prey = &spawns[i];
				}
			}
			Say(z, charname, "#clearcursor");
			DeleteAll(got = Collect(z, 1500, [](const std::vector<Packet*>&) { return false; }));
			Say(z, charname, "#si " + std::to_string(weapon));
			got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0; });
			bool summoned = SummonedItemId(got) == weapon;
			DeleteAll(got);
			if (!prey)
				printf("[ -- ] %-22s %s\n", "melee with a weapon", "skipped: no small NPC (a_..., level 3 or less) in the zone");
			else if (!summoned)
				Step(false, "melee with a weapon", "the weapon was not summoned");
			else
			{
				MoveItem(z, kCursor, 13);	// primary hand (what was there comes to the cursor)
				// Where the NPC is now (it may walk): the latest of its position updates (MobUpdate:
				// int32 count, then 15-byte SpawnPositionUpdate_Struct: id, y at 5, x at 7, z x10 at 9).
				float px = prey->x, py = prey->y, pz = prey->z;
				got = Collect(z, 3000, [](const std::vector<Packet*>&) { return false; });
				for (size_t i = 0; i < got.size(); i++)
				{
					const Packet* p = got[i];
					if (p->opcode != kMobUpdate || p->size < 4)
						continue;
					int n = p->pBuffer[0] | (p->pBuffer[1] << 8);
					for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
					{
						const unsigned char* m = p->pBuffer + 4 + k * 15;
						if ((m[0] | (m[1] << 8)) != prey->id)
							continue;
						py = (short)(m[5] | (m[6] << 8));
						px = (short)(m[7] | (m[8] << 8));
						pz = (short)(m[9] | (m[10] << 8)) / 10.0f;
					}
				}
				DeleteAll(got);
				// Where the zone has it (#loc answers for the target): the spawn list and the updates
				// can be old, and a fish or a mosquito is not where its spawn point is.
				{
					uint16_t aim[2] = { (uint16_t)prey->id, 0 };
					z.Send(kClientTarget, aim, sizeof(aim));
					z.Poll(300);
					Say(z, charname, "#loc");
					std::string where;
					std::vector<Packet*> l = Collect(z, 5000, [&](const std::vector<Packet*>& g) { return HasText(g, "s Location:", &where); });
					float fx, fy, fz;
					size_t at = where.find("Location:");
					if (at != std::string::npos && sscanf(where.c_str() + at + 9, " %f, %f, %f", &fx, &fy, &fz) == 3)
					{
						px = fx;
						py = fy;
						pz = fz;
					}
					DeleteAll(l);
				}
				unsigned char u[15];
				memset(u, 0, sizeof(u));
				short y = (short)py, x = (short)(px + 2), zz = (short)((pz + 4) * 10);	// eye height rather than the feet: line of sight; a client sends z x10
				memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
				u[3] = HeadingTowards(x, y, px, py);	// the zone only lets a player hit what it faces
				z.Send(kClientUpdate, u, sizeof(u));
				uint16_t target[2] = { (uint16_t)prey->id, 0 };
				z.Send(kClientTarget, target, sizeof(target));
				z.Poll(500);
				if (getenv("EQBOT_VERBOSE"))
				{
					Say(z, charname, "#loc");	// with a target: the target's place, as the zone has it
					std::vector<Packet*> l = Collect(z, 3000, [](const std::vector<Packet*>& g) { return HasText(g, "Location"); });
					printf("       placed at %d, %d, %d (x, y, z as sent); zone says %s\n", x, y, zz, LastTexts(l, 1).c_str());
					DeleteAll(l);
					uint16_t none[2] = { 0, 0 };
					z.Send(kClientTarget, none, sizeof(none));
					Say(z, charname, "#loc");
					l = Collect(z, 3000, [](const std::vector<Packet*>& g) { return HasText(g, "Location"); });
					printf("       and the zone has us at %s\n", LastTexts(l, 1).c_str());
					DeleteAll(l);
					z.Send(kClientTarget, target, sizeof(target));
					z.Poll(300);
				}
				uint32_t on = 1, off = 0;
				z.Send(kAutoAttack, &on, sizeof(on));
				// OP_Action: target (int32), source (int32), type (the attack skill: 0x01 slash, 0x04 punch...), damage at 12.
				// The NPC may walk or fly: the bot keeps standing next to it (its position updates).
				std::map<int, int> types;
				got.clear();
				long until = NowMs() + 15000;
				int hits = 0;
				while (NowMs() < until && hits < 4)
				{
					std::vector<Packet*> fresh = z.Poll(300);
					bool moved = false;
					for (size_t i = 0; i < fresh.size(); i++)
					{
						const Packet* p = fresh[i];
						if (p->opcode == kAction && p->size >= 16 && (p->pBuffer[0] | (p->pBuffer[1] << 8)) == prey->id)
							hits++;
						if (p->opcode == kDeath && p->size >= 18 && (p->pBuffer[0] | (p->pBuffer[1] << 8)) == prey->id)
							hits = 99;	// the last blow: Death_Struct carries its attack skill too
						if (p->opcode != kMobUpdate || p->size < 4)
							continue;
						int n = p->pBuffer[0] | (p->pBuffer[1] << 8);
						for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
						{
							const unsigned char* m = p->pBuffer + 4 + k * 15;
							if ((m[0] | (m[1] << 8)) != prey->id)
								continue;
							py = (short)(m[5] | (m[6] << 8));
							px = (short)(m[7] | (m[8] << 8));
							pz = (short)(m[9] | (m[10] << 8)) / 10.0f;
							moved = true;
						}
					}
					if (moved)
					{
						short ny = (short)py, nx = (short)(px + 2), nz = (short)((pz + 4) * 10);
						memcpy(u + 5, &ny, 2); memcpy(u + 7, &nx, 2); memcpy(u + 9, &nz, 2);
						u[3] = HeadingTowards(nx, ny, px, py);
						z.Send(kClientUpdate, u, sizeof(u));
					}
					if (getenv("EQBOT_VERBOSE"))
						for (size_t i = 0; i < fresh.size(); i++)
							if (fresh[i]->opcode != kMobUpdate)
								printf("       fight <- 0x%04x %d bytes  %s\n", (unsigned)(unsigned short)fresh[i]->opcode, (int)fresh[i]->size, HexDump(fresh[i]->pBuffer, fresh[i]->size, 20).c_str());
					got.insert(got.end(), fresh.begin(), fresh.end());
				}
				for (size_t i = 0; i < got.size(); i++)
				{
					if (got[i]->opcode == kAction && got[i]->size >= 16 && (got[i]->pBuffer[0] | (got[i]->pBuffer[1] << 8)) == prey->id)
						types[got[i]->pBuffer[8]]++;
					if (got[i]->opcode == kDeath && got[i]->size >= 18 && (got[i]->pBuffer[0] | (got[i]->pBuffer[1] << 8)) == prey->id)
						types[got[i]->pBuffer[14]]++;
				}
				std::string said = LastTexts(got, 3);
				DeleteAll(got);
				z.Send(kAutoAttack, &off, sizeof(off));
				std::string seen;
				for (std::map<int, int>::iterator it = types.begin(); it != types.end(); ++it)
				{
					char t[40];
					snprintf(t, sizeof(t), "%s0x%02x x%d", seen.empty() ? "" : ", ", it->first, it->second);
					seen += t;
				}
				bool slashes = !types.empty() && types.count(0x04) == 0 && types.count(0x01) > 0;
				Step(slashes, "melee with a weapon", (types.empty() ? std::string("no hit on ") + prey->name + "; " + said : "attack types " + seen + " on " + prey->name + " (0x01 slash, 0x04 punch)"));
				// Tidy up: the NPC dies, the weapon is destroyed.
				Say(z, charname, "#kill");
				MoveItem(z, 13, kCursor);
				z.Poll(500);
				MoveItem(z, kCursor, kDestroy);
				DeleteAll(got = Collect(z, 1500, [](const std::vector<Packet*>&) { return false; }));
			}
		}

		// A merchant sells: open the closest one, buy EQBOT_SHOP (default 5, \"-\" skips) of its cheapest
		// stack. The money it costs is checked from outside (merchant-test.sh reads the database).
		const char* shopEnv = getenv("EQBOT_SHOP");
		if (shopEnv && strcmp(shopEnv, "-") == 0)
			printf("[ -- ] %-22s %s\n", "merchant buy", "skipped (EQBOT_SHOP=-)");
		else
		{
			int qty = shopEnv ? atoi(shopEnv) : 5;
			float meX = 0, meY = 0;
			if (pp.size() >= 2416) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); }
			const SpawnInfo* merchant = ClosestMerchant(spawns, meX, meY);
			if (!merchant)
			{
				std::set<int> classes;
				for (size_t i = 0; i < spawns.size(); i++) if (spawns[i].npc == 1) classes.insert(spawns[i].cls);
				std::string cl;
				for (std::set<int>::iterator c = classes.begin(); c != classes.end(); ++c) cl += std::to_string(*c) + " ";
				printf("[ -- ] %-22s %s\n", "merchant buy", ("skipped: no merchant in the zone (NPC classes " + cl + ")").c_str());
			}
			else
			{
				std::vector<Goods> shop;
				bool opened = OpenShop(z, charname, *merchant, shop);
				int slot = -1, item = 0, cost = 0, items = (int)shop.size();
				for (size_t i = 0; i < shop.size(); i++)
					if (shop[i].stack && shop[i].cost > 0 && (slot < 0 || shop[i].cost < cost))
						{ cost = shop[i].cost; item = shop[i].item; slot = shop[i].slot; }
				if (!opened || slot < 0)
					Step(false, "merchant buy", std::string(opened ? "no stack for sale" : "the shop did not open") + " (" + merchant->name + ", " + std::to_string(items) + " items)");
				else
				{
					SendBuy(z, *merchant, slot, qty);
					std::vector<Packet*> r = Collect(z, 4000, [](const std::vector<Packet*>& g) {
						for (size_t i = 0; i < g.size(); i++) if (g[i]->opcode == 0x2720) return true;
						return HasText(g, "afford"); });
					int gotQty = -1, gotCost = -1;
					for (size_t i = 0; i < r.size(); i++)
						if (r[i]->opcode == 0x2720 && r[i]->size >= 20)
						{
							gotQty = r[i]->pBuffer[12];
							gotCost = r[i]->pBuffer[16] | (r[i]->pBuffer[17] << 8) | (r[i]->pBuffer[18] << 16) | (r[i]->pBuffer[19] << 24);
						}
					std::string said = LastTexts(r, 1);
					DeleteAll(r);
					z.Send(0x3720, 0, 0);	// close the window
					DeleteAll(r = Collect(z, 800, [](const std::vector<Packet*>&) { return false; }));
					char b[200];
					if (gotQty >= 0)
						snprintf(b, sizeof(b), "item %d x%d from %s, unit cost %d, merchant says total %d", item, gotQty, merchant->name.c_str(), cost, gotCost);
					else
						snprintf(b, sizeof(b), "item %d x%d from %s refused: %s", item, qty, merchant->name.c_str(), said.c_str());
					Step(gotQty >= 0 || said.find("afford") != std::string::npos, "merchant buy", b);
				}
			}
		}

		// OP_Death for our id among packets
		auto diedIn = [](const std::vector<Packet*>& g, int id) {
			for (size_t i = 0; i < g.size(); i++)
				if (g[i]->opcode == (int16)0x4a20 && g[i]->size >= 2 && (g[i]->pBuffer[0] | (g[i]->pBuffer[1] << 8)) == id)
					return true;
			return false; };

		// A buff lasts what its formula gives at the caster's level (30 ticks a level for Desperate Hope,
		// 360 at most) and its rune absorbs 200 points, 6 more per level above 16.
		{
			int level = at != std::string::npos && at + 56 < pp.size() ? pp[at + 56] : 0;	// level at 60, name at 4
			uint16_t aim[2] = { (uint16_t)(st.myId ? st.myId : meId), 0 };	// ourselves, not the merchant above
			z.Send(kClientTarget, aim, sizeof(aim));
			got = z.Poll(500);
			DeleteAll(got);
			Say(z, charname, "#castspell 941");
			got = z.Poll(1500);
			DeleteAll(got);
			Say(z, charname, "#showbuffs");
			got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return HasText(g, "Desperate Hope:"); });
			std::string line = LastTexts(got);
			int tics = 0, absorbs = 0;
			if (HasText(got, "Desperate Hope:", &line))
				sscanf(line.c_str() + line.find("Desperate Hope:"), "Desperate Hope: %d tics left, formula: %*d, absorbs: %d", &tics, &absorbs);
			DeleteAll(got);
			int wantTics = std::min(360, level * 30), wantRune = 200 + 6 * std::max(0, level - 16);
			snprintf(b, sizeof(b), "level %d: %d ticks (want %d), absorbs %d (want %d)", level, tics, wantTics, absorbs, wantRune);
			Step(level > 0 && (tics == wantTics || tics == wantTics - 1) && absorbs == wantRune, "buff duration", tics ? b : line);

			// The rune takes the damage of a spell (Burst of Flame on ourselves; it can be resisted).
			int left = absorbs;
			for (int tries = 0; tries < 5 && left == absorbs; tries++)
			{
				Say(z, charname, "#castspell 93");
				got = z.Poll(1500);
				DeleteAll(got);
				Say(z, charname, "#showbuffs");
				got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return HasText(g, "Desperate Hope:"); });
				line = LastTexts(got);
				if (HasText(got, "Desperate Hope:", &line))
					sscanf(line.c_str() + line.find("Desperate Hope:"), "Desperate Hope: %*d tics left, formula: %*d, absorbs: %d", &left);
				DeleteAll(got);
			}
			snprintf(b, sizeof(b), "absorbs %d after a nuke, %d before", left, absorbs);
			Step(left > 0 && left < absorbs, "rune absorbs", b);
		}

		// An NPC of a caster's class casts what its spell list has for its level: a level 45 wizard, set on
		// us while nothing can hurt us (GM #invul). A town's guards come to help: it needs hit points.
		{
			int self = st.myId ? st.myId : meId, wizard = 0;
			uint16_t aim[2] = { (uint16_t)self, 0 };
			z.Send(kClientTarget, aim, sizeof(aim));
			Say(z, charname, "#invul 1");
			Say(z, charname, "#spawn Casttest 1 45 0 30000 - 12");	// name race level material hp gender class
			got = Collect(z, 10000, [&](const std::vector<Packet*>&) {
				for (size_t i = 0; i < spawns.size(); i++)
					if (spawns[i].name.compare(0, 8, "Casttest") == 0)
						wizard = spawns[i].id;
				return wizard != 0; });
			std::string said = LastTexts(got);
			DeleteAll(got);
			int spell = 0, casts = 0;
			if (wizard)
			{
				aim[0] = (uint16_t)wizard;
				z.Send(kClientTarget, aim, sizeof(aim));
				got = z.Poll(500);
				DeleteAll(got);
				Say(z, charname, std::string("#sic ") + charname);
				got = Collect(z, 60000, [&](const std::vector<Packet*>& g) {
					casts = 0;
					for (size_t i = 0; i < g.size(); i++)
						if (g[i]->opcode == (int16)0xa920 && g[i]->size >= 6 && (g[i]->pBuffer[0] | (g[i]->pBuffer[1] << 8)) == wizard)	// BeginCast_Struct: caster id, spell id
						{
							spell = g[i]->pBuffer[4] | (g[i]->pBuffer[5] << 8);
							casts++;
						}
					return casts >= 2; });
				said = LastTexts(got);
				DeleteAll(got);
				Say(z, charname, "#kill");
			}
			got = z.Poll(1000);
			DeleteAll(got);
			aim[0] = (uint16_t)self;
			z.Send(kClientTarget, aim, sizeof(aim));
			Say(z, charname, "#invul 0");
			got = z.Poll(1000);
			DeleteAll(got);
			snprintf(b, sizeof(b), "a level 45 wizard cast %d times, spell %d last", casts, spell);
			Step(casts >= 2, "NPC caster", casts ? b : (wizard ? "no cast: " + said : "not spawned: " + said));
		}

		// A fear on ourselves (GM #castspell 304, "Chase the Moon", 6 ticks
		// at level 1 already): the zone takes control (appearance 14, 102 =
		// lose control) and gives it back (100) when the fear ends: 4 ticks at most for a player (sooner when
		// a tick's resist check breaks it), and not at once when no fear point is found (the CI zone has
		// no map). Meanwhile the zone runs us: our position updates (MobUpdate for our id) move once a
		// second, though we send none. After the checks above: running through the zone can get us killed.
		bool died = false;
		{
			int self = st.myId ? st.myId : meId;
			auto control = [&](const std::vector<Packet*>& g, int value) {
				for (size_t i = 0; i < g.size(); i++)
				{
					const unsigned char* d = g[i]->pBuffer;
					if (g[i]->opcode == (int16)0xf520 && g[i]->size >= 12 && (d[0] | (d[1] << 8)) == self
						&& (d[4] | (d[5] << 8)) == 14 && (d[8] | (d[9] << 8)) == value)
						return true;
				}
				return false; };
			uint16_t aim[2] = { (uint16_t)self, 0 };
			z.Send(kClientTarget, aim, sizeof(aim));
			got = z.Poll(500);
			DeleteAll(got);
			// The fear can be resisted like any spell, 37% of the time at level 1 (CalcResistValue): cast again, up to ten
			// times (with three, one run in twenty failed here).
			bool feared = false;
			std::string said;
			for (int tries = 0; tries < 10 && !feared; tries++)
			{
				Say(z, charname, "#castspell 304");
				got = Collect(z, 10000, [&](const std::vector<Packet*>& g) { return control(g, 102); });
				feared = control(got, 102);
				said = LastTexts(got);
				DeleteAll(got);
			}
			if (!feared)
				Step(false, "fear on a player", "no loss of control after #castspell 304: " + said);
			else
			{
				long start = NowMs();
				got = Collect(z, 45000, [&](const std::vector<Packet*>& g) { return control(g, 100); });
				bool back = control(got, 100);
				long secs = (NowMs() - start) / 1000;
				int updates = 0;
				float fx = 0, fy = 0, run = 0;
				for (size_t i = 0; i < got.size(); i++)
				{
					const Packet* p = got[i];
					if (p->opcode != (int16)0xa120 || p->size < 4)
						continue;
					int n = p->pBuffer[0] | (p->pBuffer[1] << 8);
					for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
					{
						const unsigned char* m = p->pBuffer + 4 + k * 15;
						if ((m[0] | (m[1] << 8)) != self)
							continue;
						float y = (short)(m[5] | (m[6] << 8)), x = (short)(m[7] | (m[8] << 8));
						if (updates++ > 0)
							run += sqrtf((x - fx) * (x - fx) + (y - fy) * (y - fy));
						fx = x;
						fy = y;
					}
				}
				died = diedIn(got, self);
				DeleteAll(got);
				got = z.Poll(500);	// a death fades the fear first
				died = died || diedIn(got, self);
				DeleteAll(got);
				if (back)
					snprintf(b, sizeof(b), "control lost, run %.0f units by the zone (%d updates), back after %ld s (24 s at most)", run, updates, secs);
				else
					snprintf(b, sizeof(b), "control not back after %ld s", secs);
				Step(back && secs >= 3 && secs <= 32 && updates >= 3 && run >= 20, "fear on a player", b);
			}
		}

		// EQBOT_DEATH=1 (the character dies): a heal that lands on a player who has just died, then a tick.
		// The zone counted a second death, without a killer, and crashed on it.
		auto deathCheck = [&]() {
			if (!getenv("EQBOT_DEATH"))
				return;
			int self = st.myId ? st.myId : meId;
			std::string notKilled = "not killed";
			if (!died)
			{
				uint16_t aim[2] = { (uint16_t)self, 0 };
				z.Send(kClientTarget, aim, sizeof(aim));
				// Cazic Touch; it can be resisted like any spell: up to five times
				for (int cast = 0; cast < 5 && !died; cast++)
				{
					Say(z, charname, "#castspell 982");
					got = Collect(z, 5000, [&](const std::vector<Packet*>& g) { return diedIn(g, self); });
					died = diedIn(got, self);
					if (!died)
					{
						notKilled = "not killed by #castspell 982: " + LastTexts(got);
						printf("[ -- ] %-22s %s\n", "heal on a dead player", notKilled.c_str());
					}
					DeleteAll(got);
				}
			}
			Say(z, charname, "#castspell 941");
			got = Collect(z, 14000, [](const std::vector<Packet*>&) { return false; });	// two ticks
			bool again = diedIn(got, self);
			DeleteAll(got);
			Say(z, charname, "#loc");
			got = Collect(z, 10000, [](const std::vector<Packet*>& g) { return HasText(g, "Current Location"); });
			bool alive = HasText(got, "Current Location");
			DeleteAll(got);
			Step(died && !again && alive, "heal on a dead player", !died ? notKilled.c_str()
				: again ? "died twice" : alive ? "one death, the zone still answers" : "the zone no longer answers");
		};

		// A creature the zone does not hold comes when it is called, as quests do (GetNPCType reads it then): Sir Ariam, level 1, of Befallen.
		{
			auto called = [&]() {
				for (size_t i = 0; i < spawns.size(); i++)
					if (spawns[i].name.find("Sir_Ariam") != std::string::npos)
						return spawns[i].id;
				return 0; };
			Say(z, charname, "#npctypespawn 36091");
			got = Collect(z, 5000, [&](const std::vector<Packet*>&) { return called() != 0; });
			Step(called() != 0 || st.zone == "befallen", "a creature from afar", called() ? "came" : "did not come: " + LastTexts(got));
			DeleteAll(got);
			if (called())
			{
				uint16_t aim[2] = { (uint16_t)called(), 0 };
				z.Send(kClientTarget, aim, sizeof(aim));
				z.Poll(300);
				Say(z, charname, "#kill");
				z.Poll(1000);
			}
		}

		// A quest NPC answers a hail (the zone's Perl quests work).
		const char* hailName = getenv("EQBOT_HAIL") ? getenv("EQBOT_HAIL") : "Brohan_Ironforge";
		if (strcmp(hailName, "-") == 0)
		{
			printf("[ -- ] %-22s %s\n", "quest hail", "skipped (EQBOT_HAIL=-)");
			deathCheck();
			g_spawns = 0;
			z.Disconnect();
			return failures ? 1 : 0;
		}
		SpawnInfo found;
		auto findNpc = [&]() {
			for (size_t i = 0; i < spawns.size(); i++)
				if (spawns[i].npc == 1 && spawns[i].name.compare(0, strlen(hailName), hailName) == 0)
				{
					found = spawns[i];
					return true;
				}
			return false; };
		if (!findNpc())
			DeleteAll(got = Collect(z, 15000, [&](const std::vector<Packet*>&) { return findNpc(); }));
		const SpawnInfo* npc = findNpc() ? &found : 0;
		if (!npc)
			Step(false, "quest hail", std::string(hailName) + " not in " + st.zone + " (EQBOT_HAIL=<npc name>)");
		else
		{
			// Stand next to the NPC (the zone takes the client's word for its position), target it, hail.
			unsigned char u[15];
			memset(u, 0, sizeof(u));
			u[0] = meId & 0xFF; u[1] = meId >> 8;
			short y = (short)npc->y, x = (short)(npc->x + 3), zz = (short)(npc->z * 10);
			memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
			z.Send(kClientUpdate, u, sizeof(u));
			uint16_t target[2] = { (uint16_t)npc->id, 0 };
			z.Send(kClientTarget, target, sizeof(target));
			z.Poll(1000);
			std::string display = npc->name;
			for (size_t i = 0; i < display.size(); i++) if (display[i] == '_') display[i] = ' ';
			while (!display.empty() && isdigit((unsigned char)display[display.size() - 1])) display.erase(display.size() - 1);
			Say(z, charname, "Hail, " + display);
			got = Collect(z, 10000, [&](const std::vector<Packet*>& g) { return HasText(g, display + ":"); });
			bool answered = HasText(got, display + ":", &text);
			Step(answered, "quest hail", answered ? text.substr(0, 90) : LastTexts(got));
			DeleteAll(got);
		}

		deathCheck();
		g_spawns = 0;
		z.Disconnect();
		return failures ? 1 : 0;
	}

	// OP_Action (target, source, type at 8, spell at 10): something of ours reached the target
	bool IsBlow(const Packet* p, int source, int target)
	{
		return p->opcode == kAction && p->size >= 16 && (p->pBuffer[0] | (p->pBuffer[1] << 8)) == target &&
		       (p->pBuffer[4] | (p->pBuffer[5] << 8)) == source;
	}

	// Something to hit, next to us (GM #spawn; nothing hurts us meanwhile): auto-attack until enough() is content or ms have
	// gone. Returns its id, 0 when it did not appear.
	int HitDummy(EqSession& z, const std::string& charname, const std::vector<SpawnInfo>& spawns, const std::string& name, int ms, std::string& said,
	             const std::function<bool(const std::vector<Packet*>&, int)>& enough)
	{
		Say(z, charname, "#invul 1");
		Say(z, charname, "#spawn " + name + " 1 1 0 30000 - 1");	// name race level material hp gender class
		int prey = 0;
		Drop(Collect(z, 10000, [&](const std::vector<Packet*>&) {
			for (size_t i = 0; i < spawns.size(); i++)
				if (spawns[i].name.compare(0, name.size(), name) == 0)
					prey = spawns[i].id;
			return prey != 0; }));
		if (prey)
		{
			uint16_t aim[2] = { (uint16_t)prey, 0 };
			z.Send(kClientTarget, aim, sizeof(aim));
			Say(z, charname, "#loc");
			std::string where;
			Drop(Collect(z, 5000, [&](const std::vector<Packet*>& g) { return HasText(g, "s Location:", &where); }));
			float px = 0, py = 0, pz = 0;
			size_t at = where.find("Location:");
			if (at != std::string::npos)
				sscanf(where.c_str() + at + 9, " %f, %f, %f", &px, &py, &pz);
			unsigned char u[15];
			memset(u, 0, sizeof(u));
			short y = (short)py, x = (short)(px + 2), zz = (short)(pz * 10);
			memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
			u[3] = HeadingTowards(x, y, px, py);
			z.Send(kClientUpdate, u, sizeof(u));
			uint32_t on = 1, off = 0;
			z.Send(kAutoAttack, &on, sizeof(on));
			std::vector<Packet*> got = Collect(z, ms, [&](const std::vector<Packet*>& g) { return enough(g, prey); });
			said = LastTexts(got, 3);
			DeleteAll(got);
			z.Send(kAutoAttack, &off, sizeof(off));
			Say(z, charname, "#kill");
		}
		Say(z, charname, "#invul 0");
		return prey;
	}

	// eqbot effects: items do what they say. The client is told the spell of a weapon and of a worn item, and what is one per
	// character; a second one is refused, by the zone and by a merchant (when one here sells the weapon); the worn spell heals; the
	// weapon's goes off on what it hits. GM account, with 255 in dexterity or it takes long.
	int Effects(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname)
	{
		struct { int id, slot, spell, type; const char* step; } things[2] = {
			{ 11503, 17, 949, 2, "a worn effect" },		// Rubicite Breastplate: Rubicite Aura, 3 hit points a tick
			{ 6692, 13, 94, 0, "a weapon's effect" } };	// Smoldering Brand: Burn, at any level
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		std::vector<SpawnInfo> spawns = DecodeSpawns(st.spawnPackets);
		for (size_t i = 0; i < st.newSpawnPackets.size(); i++)
		{
			std::vector<unsigned char> d = st.newSpawnPackets[i];
			Decrypt(d, 0, 0x65e7, 9, 13, false);
			spawns.push_back(ParseSpawn(&d[4]));
		}
		g_spawns = &spawns;
		auto nothing = [](const std::vector<Packet*>&) { return false; };
		uint16_t self[2] = { (uint16_t)st.myId, 0 };
		std::vector<Packet*> got;
		char b[200];
		Say(z, charname, "#clearcursor");
		Drop(Collect(z, 1500, nothing));
		z.Send(kClientTarget, self, sizeof(self));
		for (int t = 0; t < 2; t++)
		{
			std::string summon = "#si " + std::to_string(things[t].id);
			Say(z, charname, summon);
			got = Collect(z, 30000, [](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0; });
			int spell = 0, type = -1;
			char lore = 0;
			for (size_t i = 0; i < got.size(); i++)
				if (got[i]->opcode == kSummonedItem && got[i]->size >= 222)
				{
					const unsigned char* it = got[i]->pBuffer;
					lore = (char)it[35]; type = it[219]; spell = it[220] | (it[221] << 8);
				}
			DeleteAll(got);
			snprintf(b, sizeof(b), "item %d: spell %d type %d, %s", things[t].id, spell, type, lore == '*' ? "one per character" : "any number");
			Step(spell == things[t].spell && type == things[t].type && lore == '*', things[t].step, b);
			MoveItem(z, kCursor, things[t].slot);
			Drop(Collect(z, 1500, nothing));
			Say(z, charname, summon);
			std::string refusal;
			got = Collect(z, 5000, [&](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0 || HasText(g, "Duplicate Lore", &refusal); });
			Step(!refusal.empty(), "a second one", refusal.empty() ? "given" : "refused: " + refusal);
			DeleteAll(got);
			Say(z, charname, "#clearcursor");
			Drop(Collect(z, 1000, nothing));
		}
		// a merchant asks no money for what it does not sell
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		float meX = 0, meY = 0;
		if (pp.size() >= 2416) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); }
		const SpawnInfo* merchant = ClosestMerchant(spawns, meX, meY);
		std::vector<Goods> shop;
		int slot = -1;
		if (merchant && OpenShop(z, charname, *merchant, shop))
			for (size_t i = 0; i < shop.size(); i++)
				if (shop[i].item == things[1].id)
					slot = shop[i].slot;
		if (slot < 0)
			printf("[ -- ] %-22s %s\n", "a second one bought", (std::string("skipped: not sold by ") + (merchant ? merchant->name : "anybody")).c_str());
		else
		{
			SendBuy(z, *merchant, slot, 1);
			std::string refusal;
			bool sold = false;
			got = Collect(z, 5000, [&](const std::vector<Packet*>& g) {
				for (size_t i = 0; i < g.size(); i++) if (g[i]->opcode == 0x2720) sold = true;
				return sold || HasText(g, "Duplicate Lore", &refusal); });
			Step(!sold && !refusal.empty(), "a second one bought", sold ? "sold" : refusal.empty() ? LastTexts(got) : "refused: " + refusal);
			DeleteAll(got);
			z.Send(0x3720, 0, 0);	// close the window
			Drop(Collect(z, 800, nothing));
		}
		// hurt a little, we heal by three more a tick (alone: 1 standing, none when hungry)
		z.Send(kClientTarget, self, sizeof(self));
		std::string ticks;
		int most = 0;
		bool hurt = false;
		auto ourHp = [&](const std::vector<Packet*>& g) {
			int last = -1;
			most = 0; ticks.clear();
			for (size_t i = 0; i < g.size(); i++)
				if (g[i]->opcode == (int16)0xb220 && g[i]->size >= 12 && (g[i]->pBuffer[0] | (g[i]->pBuffer[1] << 8)) == st.myId)	// SpawnHPUpdate: id, cur, max
				{
					int hp[2];
					memcpy(hp, g[i]->pBuffer + 4, 8);
					hurt = hp[0] < hp[1];
					if (last >= 0 && hp[0] - last > most) most = hp[0] - last;
					last = hp[0];
					ticks += (ticks.empty() ? "" : " ") + std::to_string(hp[0]) + "/" + std::to_string(hp[1]);
				} };
		for (int cast = 0; cast < 6 && !hurt; cast++)	// (it can be resisted)
		{
			Say(z, charname, "#castspell 94");
			Drop(Collect(z, 5000, [&](const std::vector<Packet*>& g) { ourHp(g); return hurt; }));
		}
		if (hurt)
			Drop(Collect(z, 40000, [&](const std::vector<Packet*>& g) { ourHp(g); return most >= 3; }));
		Step(most >= 3, "the worn one heals", (hurt ? "hit points: " : "not hurt; hit points: ") + (ticks.empty() ? "no news" : ticks));
		// and the weapon burns what it hits
		int blows = 0, burns = 0;
		std::string said;
		// (about one blow in twenty sets it off and lands: five minutes, fifty blows, had it fail one run in fourteen; "resisted" is off too)
		int prey = HitDummy(z, charname, spawns, "Effecttest", 600000, said, [&](const std::vector<Packet*>& g, int dummy) {
			blows = 0; burns = HasText(g, "resisted your Burn spell") ? 1 : 0;
			for (size_t i = 0; i < g.size(); i++)
				if (IsBlow(g[i], st.myId, dummy))
					{ if ((g[i]->pBuffer[10] | (g[i]->pBuffer[11] << 8)) == things[1].spell) burns++; else blows++; }
			return burns > 0; });
		snprintf(b, sizeof(b), "spell %d after %d blows", things[1].spell, blows);
		Step(burns > 0, "the weapon's goes off", !prey ? "nothing to hit: not spawned" : burns ? std::string(b) : "never in " + std::to_string(blows) + " blows: " + said);
		for (int t = 0; t < 2; t++)
		{
			MoveItem(z, things[t].slot, kCursor);
			z.Poll(500);
			MoveItem(z, kCursor, kDestroy);
			Drop(Collect(z, 1000, nothing));
		}
		g_spawns = 0;
		z.Disconnect();
		return failures ? 1 : 0;
	}

	// eqbot wield: a weapon taken back from our corpse hits like a weapon. The zone put it in the hand, but melee read
	// the one it knew at zone-in, none: bare hands until the next zone. GM account; the character dies.
	int Wield(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname)
	{
		const int weapon = getenv("EQBOT_WEAPON") ? atoi(getenv("EQBOT_WEAPON")) : 11924;	// a slashing one any class wields
		auto nothing = [](const std::vector<Packet*>&) { return false; };
		std::vector<Packet*> got;
		float diedZ = 0;
		{
			EqSession z;
			ZoneState st;
			if (!EnterZone(host, user, pass, charname, z, st))
				return 1;
			std::vector<unsigned char> pp = DecodeProfile(st.profile);
			if (pp.size() >= 2420) memcpy(&diedZ, &pp[2416], 4);
			Say(z, charname, "#clearcursor");
			DeleteAll(got = Collect(z, 1500, nothing));
			Say(z, charname, "#si " + std::to_string(weapon));
			got = Collect(z, 30000, [](const std::vector<Packet*>& g) { return SummonedItemId(g) != 0; });
			bool summoned = SummonedItemId(got) == weapon, died = false;
			DeleteAll(got);
			MoveItem(z, kCursor, 13);
			DeleteAll(got = Collect(z, 1500, nothing));
			uint16_t self[2] = { (uint16_t)st.myId, 0 };
			z.Send(kClientTarget, self, sizeof(self));
			for (int cast = 0; cast < 5 && !died; cast++)	// Cazic Touch, it can be resisted
			{
				Say(z, charname, "#castspell 982");
				got = Collect(z, 5000, [&](const std::vector<Packet*>& g) {
					for (size_t i = 0; i < g.size(); i++)
						if (g[i]->opcode == kDeath && g[i]->size >= 2 && (g[i]->pBuffer[0] | (g[i]->pBuffer[1] << 8)) == st.myId)
							died = true;
					return died; });
				DeleteAll(got);
			}
			Step(summoned && died, "die, weapon in hand", !summoned ? "the weapon was not summoned" : died ? "dead" : "not killed by #castspell 982");
			z.Disconnect();
			if (!summoned || !died)
				return 1;
		}
		EqSession z;
		ZoneState st;
		bool in = false;
		for (int i = 0; i < 6 && !in; i++)	// (World holds the last session for a while)
		{
			std::this_thread::sleep_for(std::chrono::seconds(20));
			st = ZoneState();
			in = EnterZone(host, user, pass, charname, z, st);
		}
		if (!in)
			return 1;
		failures = 0;	// (those of the logins refused meanwhile)
		std::vector<SpawnInfo> spawns = DecodeSpawns(st.spawnPackets);
		for (size_t i = 0; i < st.newSpawnPackets.size(); i++)
		{
			std::vector<unsigned char> d = st.newSpawnPackets[i];
			Decrypt(d, 0, 0x65e7, 9, 13, false);
			spawns.push_back(ParseSpawn(&d[4]));
		}
		g_spawns = &spawns;
		// every corpse of ours: the last one holds the weapon
		int inHand = 0, onCorpses = 0;
		float corpseZ = -9999;
		for (size_t i = 0; i < spawns.size(); i++)
		{
			if (spawns[i].name.compare(0, charname.size() + 2, charname + "'s") != 0)
				continue;
			uint32_t corpse = spawns[i].id;
			if (fabsf(spawns[i].z - diedZ) < fabsf(corpseZ - diedZ)) corpseZ = spawns[i].z;
			z.Send(0x4e20, &corpse, sizeof(corpse));	// OP_LootRequest
			got = Collect(z, 3000, nothing);
			for (size_t k = 0; k < got.size(); k++)
				if (got[k]->opcode == (int16)0x5220 && got[k]->size >= 136)	// ItemOnCorpse
				{
					unsigned char li[16];	// LootingItem_Struct: corpse, us, slot, 1: into the packs, or on
					memset(li, 0, sizeof(li));
					memcpy(li, &corpse, 4);
					li[4] = st.myId & 0xff; li[5] = st.myId >> 8;
					li[8] = got[k]->pBuffer[134]; li[9] = got[k]->pBuffer[135];
					li[12] = 1;
					z.Send((int16)0xa020, li, sizeof(li));
					onCorpses++;
				}
			DeleteAll(got);
			got = Collect(z, 2000, nothing);
			for (size_t k = 0; k < got.size(); k++)
				if (got[k]->opcode == (int16)0x3120 && got[k]->size >= 136 && (got[k]->pBuffer[134] | (got[k]->pBuffer[135] << 8)) == 13)
					inHand = got[k]->pBuffer[130] | (got[k]->pBuffer[131] << 8);
			DeleteAll(got);
			z.Send(0x4f20, &corpse, sizeof(corpse));	// OP_EndLootRequest
			DeleteAll(got = Collect(z, 1000, nothing));
		}
		char b[160];
		snprintf(b, sizeof(b), "%d things on our corpses, item %d in the hand (want %d)", onCorpses, inHand, weapon);
		Step(inHand == weapon, "weapon taken back", b);
		snprintf(b, sizeof(b), "at %.1f, we died at %.1f", corpseZ, diedZ);
		Step(fabsf(corpseZ - diedZ) < 1, "the height of our corpse", b);	// (a bot looks for it on that floor)
		std::map<int, int> types;
		std::string said;
		int prey = HitDummy(z, charname, spawns, "Wieldtest", 25000, said, [&](const std::vector<Packet*>& g, int dummy) {
			types.clear();
			int n = 0;
			for (size_t i = 0; i < g.size(); i++)
				if (IsBlow(g[i], st.myId, dummy))
					{ types[g[i]->pBuffer[8]]++; n++; }
			return n >= 4; });
		std::string seen;
		for (std::map<int, int>::iterator it = types.begin(); it != types.end(); ++it)
		{
			snprintf(b, sizeof(b), "%s0x%02x x%d", seen.empty() ? "" : ", ", it->first, it->second);
			seen += b;
		}
		Step(types.count(0x01) && !types.count(0x04), "it hits like a weapon", !prey ? "nothing to hit: not spawned" : types.empty() ? "no blow: " + said
			: "attack types " + seen + " (0x01 slash, 0x04 punch)");
		MoveItem(z, 13, kCursor);
		z.Poll(500);
		MoveItem(z, kCursor, kDestroy);
		DeleteAll(got = Collect(z, 1500, nothing));
		g_spawns = 0;
		z.Disconnect();
		return failures ? 1 : 0;
	}

	// ---- walk: a bot that walks waypoints (bots milestone 1, docs/bots-design.md) ----

	struct Waypoint { float x, y, z; };

	// One decision line per action, the format docs/bots-design.md 6.1 verifies the milestones on.
	void BotLog(const std::string& bot, const std::string& zone, const char* fmt, ...)
	{
		char text[400];
		va_list args;
		va_start(args, fmt);
		vsnprintf(text, sizeof(text), fmt, args);
		va_end(args);
		struct timeval tv;
		gettimeofday(&tv, 0);
		printf("t=%ld.%03ld bot=%s zone=%s %s\n", (long)tv.tv_sec, (long)(tv.tv_usec / 1000), bot.c_str(), zone.c_str(), text);
		fflush(stdout);
	}

	int Walk(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	         const std::string& file, int seconds)
	{
		std::vector<Waypoint> wps;
		FILE* f = fopen(file.c_str(), "r");
		if (f)
		{
			Waypoint w;
			while (fscanf(f, "%f %f %f", &w.x, &w.y, &w.z) == 3)
				wps.push_back(w);
			fclose(f);
		}
		if (wps.size() < 2)
		{
			fprintf(stderr, "walk: %s needs at least 2 waypoints (x y z per line)\n", file.c_str());
			return 2;
		}
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
		{
			BotLog(charname, "-", "action=Login result=failed");
			return 1;
		}
		BotLog(charname, st.zone, "action=EnterZone id=%d waypoints=%d", st.myId, (int)wps.size());
		const float speed = getenv("EQBOT_SPEED") ? atof(getenv("EQBOT_SPEED")) : kRunSpeed;	// units/s
		const int tickMs = 250;
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		Waypoint at = wps[0];
		if (pp.size() >= 2420)
		{
			memcpy(&at.y, &pp[2408], 4);
			memcpy(&at.x, &pp[2412], 4);
			memcpy(&at.z, &pp[2416], 4);
		}
		long start = NowMs(), lastStatus = start, lastTick = start;
		long packetsIn = 0, packetsOut = 0, arrivals = 0;
		int next = 0, dir = 1;
		bool moving = false;
		while (NowMs() - start < seconds * 1000L)
		{
			const Waypoint& to = wps[next];
			float dx = to.x - at.x, dy = to.y - at.y, dz = to.z - at.z;
			float dist = sqrtf(dx * dx + dy * dy);
			if (!moving)
			{
				BotLog(charname, st.zone, "action=MoveTo wp=%d target=%.1f,%.1f,%.1f dist=%.1f", next, to.x, to.y, to.z, dist);
				moving = true;
			}
			long now = NowMs();
			float step = speed * (now - lastTick) / 1000.0f;	// the time really gone since the last update
			lastTick = now;
			bool arrived = dist <= step;
			if (arrived)
				at = to;
			else
			{
				at.x += dx / dist * step;
				at.y += dy / dist * step;
				at.z += dz / dist * step;	// between two grid points the ground is close to the line
			}
			unsigned char u[15];
			memset(u, 0, sizeof(u));
			short y = (short)at.y, x = (short)at.x, zz = (short)(at.z * 10);	// a client sends z x10
			u[0] = st.myId & 0xff; u[1] = st.myId >> 8;
			u[2] = arrived ? 0 : AnimForSpeed(speed);
			u[3] = HeadingTowards(at.x, at.y, to.x, to.y);
			memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
			z.Send(kClientUpdate, u, sizeof(u));
			packetsOut++;
			// wait out the tick (Poll returns as soon as a packet comes), keep our id when it comes
			long tickEnd = NowMs() + tickMs;
			while (NowMs() < tickEnd)
			{
				std::vector<Packet*> got = z.Poll((int)(tickEnd - NowMs()));
				packetsIn += got.size();
				for (size_t i = 0; i < got.size(); i++)
					if (got[i]->opcode == (int16)0xf520 && got[i]->size >= 12 && (got[i]->pBuffer[4] | (got[i]->pBuffer[5] << 8)) == 16
						&& st.myId == 0)
					{
						st.myId = got[i]->pBuffer[8] | (got[i]->pBuffer[9] << 8);
						BotLog(charname, st.zone, "action=Identify id=%d", st.myId);
					}
				DeleteAll(got);
			}
			if (arrived)
			{
				arrivals++;
				moving = false;
				BotLog(charname, st.zone, "action=Arrive wp=%d at=%.1f,%.1f,%.1f", next, at.x, at.y, at.z);
				// EQBOT_VERIFY (GM accounts only): every 5th arrival, where does the zone have us?
				if (getenv("EQBOT_VERIFY") && arrivals % 5 == 0)
				{
					uint16_t none[2] = { 0, 0 };
					z.Send(kClientTarget, none, sizeof(none));
					Say(z, charname, "#loc");
					std::string where;
					std::vector<Packet*> l = Collect(z, 5000, [&](const std::vector<Packet*>& g) { return HasText(g, "Current Location:", &where); });
					packetsIn += l.size();
					DeleteAll(l);
					float sx, sy, sz;
					size_t pos = where.find("Location:");
					if (pos != std::string::npos && sscanf(where.c_str() + pos + 9, " %f, %f, %f", &sx, &sy, &sz) == 3)
						BotLog(charname, st.zone, "action=Verify server=%.1f,%.1f,%.1f diff=%.1f", sx, sy, sz,
							sqrtf((sx - at.x) * (sx - at.x) + (sy - at.y) * (sy - at.y)));
					else
						BotLog(charname, st.zone, "action=Verify result=no-answer");
					lastTick = NowMs();
				}
				// rest a moment at every third point: sit, then stand
				if (arrivals % 3 == 0)
				{
					unsigned char sa[12];
					memset(sa, 0, sizeof(sa));
					sa[0] = st.myId & 0xff; sa[1] = st.myId >> 8; sa[4] = 14; sa[8] = 110;
					z.Send((int16)0xf520, sa, sizeof(sa));
					BotLog(charname, st.zone, "action=Sit");
					long until = NowMs() + 3000;
					while (NowMs() < until) { std::vector<Packet*> g = z.Poll(250); packetsIn += g.size(); DeleteAll(g); }
					lastTick = NowMs();	// sitting is not walking
					sa[8] = 100;
					z.Send((int16)0xf520, sa, sizeof(sa));
					packetsOut += 2;
					BotLog(charname, st.zone, "action=Stand");
				}
				if (next + dir < 0 || next + dir >= (int)wps.size())
					dir = -dir;		// walk the grid back and forth
				next += dir;
			}
			if (NowMs() - lastStatus >= 30000)
			{
				double secs = (NowMs() - start) / 1000.0;
				BotLog(charname, st.zone, "action=Status pos=%.1f,%.1f,%.1f arrivals=%ld in_pps=%.1f out_pps=%.1f", at.x, at.y, at.z, arrivals, packetsIn / secs, packetsOut / secs);
				lastStatus = NowMs();
			}
		}
		double secs = (NowMs() - start) / 1000.0;
		BotLog(charname, st.zone, "action=Done arrivals=%ld seconds=%.0f in_pps=%.1f out_pps=%.1f", arrivals, secs, packetsIn / secs, packetsOut / secs);
		z.Disconnect();
		return 0;
	}


	// ---- sensors: what a player would find wrong, one line each (tools/botd/bugreport.py groups them) ----
	// action=Anomaly kind=<kind> ...; the same kind from the same bot at most once a minute, with the
	// number of repeats it stood for.
	void Anomaly(const std::string& bot, const std::string& zone, const char* kind, const char* fmt, ...)
	{
		static std::map<std::string, std::pair<long, int> > last;	// kind -> (time, repeats since)
		std::pair<long, int>& l = last[kind];
		long now = NowMs();
		if (l.first && now - l.first < 60000) { l.second++; return; }
		char detail[400];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(detail, sizeof(detail), fmt, ap);
		va_end(ap);
		BotLog(bot, zone, "action=Anomaly kind=%s %s repeats=%d", kind, detail, l.second);
		l = std::make_pair(now, 0);
	}

	// A spawn the client could not make sense of (a corpse 1e22 big took every click)
	void CheckSpawn(const std::string& bot, const std::string& zone, const SpawnInfo& si)
	{
		if (!(si.size >= -1 && si.size <= 100))
			Anomaly(bot, zone, "bad_spawn", "spawn=%s(%d) why=size size=%g", si.name.c_str(), si.id, si.size);
		else if (si.size < 0)	// 1339 npc_types rows hold -1 (the import's "race default"?): data to look at
			Anomaly(bot, zone, "npc_data", "spawn=%s(%d) why=negative_size size=%g", si.name.c_str(), si.id, si.size);
		else if (si.npc == 1 && (si.level == 0 || si.level > 100))
			Anomaly(bot, zone, "bad_spawn", "spawn=%s(%d) why=level level=%d", si.name.c_str(), si.id, si.level);
		else if (fabsf(si.x) > 30000 || fabsf(si.y) > 30000 || si.name.empty())
			Anomaly(bot, zone, "bad_spawn", "spawn=%s(%d) why=position pos=%.0f,%.0f", si.name.c_str(), si.id, si.x, si.y);
	}

	// ---- chat (milestone 4): the bots ask tools/botd/chatd.py for their words ----
	// One request at a time per bot, on its own thread: the game loop never waits for it, and an
	// answer older than 10 s is dropped. CHATD_PORT (default 7780) on 127.0.0.1.

	std::string JsonEscape(const std::string& in)
	{
		std::string out;
		for (size_t i = 0; i < in.size(); i++)
		{
			unsigned char c = in[i];
			if (c == '"' || c == '\\') { out += '\\'; out += c; }
			else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
			else if (c < 0x80) out += c;
			else { out += (char)(0xc0 | (c >> 6)); out += (char)(0x80 | (c & 0x3f)); }	// game text is Latin-1
		}
		return out;
	}

	// The string value of "key" in a flat JSON object (enough for chatd's answers).
	std::string JsonString(const std::string& json, const std::string& key)
	{
		size_t k = json.find("\"" + key + "\"");
		if (k == std::string::npos) return "";
		size_t q = json.find('"', json.find(':', k) + 1);
		if (q == std::string::npos) return "";
		std::string out;
		for (size_t i = q + 1; i < json.size() && json[i] != '"'; i++)
		{
			if (json[i] == '\\' && i + 1 < json.size())
			{
				i++;
				if (json[i] == 'u' && i + 4 < json.size())
				{
					int cp = (int)strtol(json.substr(i + 1, 4).c_str(), 0, 16);
					out += cp < 256 ? (char)cp : '?';	// back to Latin-1 for the game
					i += 4;
				}
				else out += json[i] == 'n' ? ' ' : json[i];
			}
			else if ((unsigned char)json[i] >= 0xc0 && i + 1 < json.size())
			{
				int cp = ((json[i] & 0x1f) << 6) | (json[i + 1] & 0x3f);
				out += cp < 256 ? (char)cp : '?';
				i++;
			}
			else out += json[i];
		}
		return out;
	}

	std::string HttpPost(const std::string& path, const std::string& body, int timeoutSec)
	{
		int port = getenv("CHATD_PORT") ? atoi(getenv("CHATD_PORT")) : 7780;
		int fd = socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) return "";
		struct timeval tv = { timeoutSec, 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		std::string out;
		if (connect(fd, (sockaddr*)&a, sizeof(a)) == 0)
		{
			char head[256];
			snprintf(head, sizeof(head), "POST %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n",
			         path.c_str(), (int)body.size());
			std::string req = head + body;
			if (send(fd, req.data(), req.size(), 0) == (ssize_t)req.size())
			{
				char buf[4096];
				ssize_t n;
				while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
					out.append(buf, n);
			}
		}
		close(fd);
		size_t body0 = out.find("\r\n\r\n");
		return body0 == std::string::npos ? "" : out.substr(body0 + 4);
	}

	struct ChatJob
	{
		std::mutex m;
		bool done;
		std::string answer;
		ChatJob() : done(false) {}
	};

	struct ChatLine { std::string channel, to, text, source; long asked; };

	class ChatClient
	{
	public:
		ChatClient() : asked(0) {}
		// starts a request unless one is pending; `channel`/`to` say where the answer goes
		bool Ask(const std::string& path, const std::string& body, const std::string& channel, const std::string& to)
		{
			if (job) return false;
			job.reset(new ChatJob());
			std::shared_ptr<ChatJob> j = job;
			std::thread([j, path, body]() {
				std::string a = HttpPost(path, body, 10);
				std::lock_guard<std::mutex> l(j->m);
				j->answer = a;
				j->done = true;
			}).detach();
			replyChannel = channel;
			replyTo = to;
			asked = NowMs();
			return true;
		}
		// the answer when it came (empty text: nothing to say), false while pending
		bool Take(ChatLine& line)
		{
			if (!job) return false;
			std::string a;
			{
				std::lock_guard<std::mutex> l(job->m);
				if (!job->done)
				{
					if (NowMs() - asked < 10000) return false;
					a = "";	// too late: dropped (the thread ends on its own)
				}
				else a = job->answer;
			}
			job.reset();
			line.channel = replyChannel;
			line.to = replyTo;
			line.text = JsonString(a, "text");
			line.source = JsonString(a, "source");
			line.asked = asked;
			return true;
		}
	private:
		std::shared_ptr<ChatJob> job;
		std::string replyChannel, replyTo;
		long asked;
	};

	// OP_ChannelMessage: target[32], sender[32], language at 64, channel at 66, text at 70
	void SendChat(EqSession& z, const std::string& me, int channel, const std::string& to, const std::string& text)
	{
		std::vector<unsigned char> b(70 + text.size() + 1, 0);
		strncpy((char*)&b[0], to.c_str(), 31);
		strncpy((char*)&b[32], me.c_str(), 31);
		b[66] = channel;
		memcpy(&b[70], text.c_str(), text.size());
		z.Send(kChannelMessage, &b[0], b.size());
	}

	// ---- chat: says so many lines, each of which must come back as it was written, percent signs and all. The zone read the
	// guilds again for each line without freeing them (240 KB): ci-e2e.sh looks at its memory before and after ----
	int Chat(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname, int lines)
	{
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		{ std::vector<Packet*> early = z.PollFor(1500); DeleteAll(early); }
		int back = 0;
		std::string wrong;
		auto hear = [&](int ms) {
			std::vector<Packet*> got = z.PollFor(ms);
			for (size_t i = 0; i < got.size(); i++)
			{
				const Packet* p = got[i];
				if (p->opcode != kChannelMessage || p->size <= 70 || p->pBuffer[66] != 8)
					continue;
				std::string text((const char*)p->pBuffer + 70, strnlen((const char*)p->pBuffer + 70, p->size - 70));
				if (text == "100% sure, %s and %d: line " + std::to_string(back)) back++;
				else if (wrong.empty()) wrong = text;
			}
			DeleteAll(got);
		};
		for (int i = 0; i < lines; i++)
		{
			SendChat(z, charname, 8, "", "100% sure, %s and %d: line " + std::to_string(i));
			hear(30);
		}
		for (int i = 0; i < 100 && back < lines && wrong.empty(); i++)
			hear(100);
		Step(back == lines, "chat", std::to_string(back) + " of " + std::to_string(lines) + " lines came back as written" + (wrong.empty() ? "" : "; first other one: " + wrong));
		z.Disconnect();
		return failures ? 1 : 0;
	}

	// ---- group: three players in the zone at once, each read by its own thread ----
	class Player
	{
	public:
		std::string name;
		ZoneState st;
		Player() : stop(false) {}
		~Player() { Leave(); }
		bool Enter(const std::string& host, const std::string& pass, const std::string& userAndChar)
		{
			size_t colon = userAndChar.find(':');
			name = userAndChar.substr(colon + 1);
			if (colon == std::string::npos || !EnterZone(host, userAndChar.substr(0, colon), pass, name, z, st))
				return false;
			reader = std::thread([this]() {
				while (!stop)
				{
					{
						std::lock_guard<std::mutex> l(m);
						std::vector<Packet*> got = z.PollFor(40);
						for (size_t i = 0; i < got.size(); i++)
						{
							const unsigned char* b = got[i]->pBuffer;
							if (got[i]->opcode == (int16)0x2640 && got[i]->size >= 225)	// GroupUpdate: sender[32] at 32, action at 224
								heard += (b[224] == 0 ? "+" : b[224] == 3 ? "-" : b[224] == 4 ? "over" : "?")
								       + (b[224] == 4 ? "" : std::string((const char*)b + 32, strnlen((const char*)b + 32, 32))) + " ";
							else if (got[i]->opcode == kChannelMessage && got[i]->size > 70)
								heard += "said ";
						}
						DeleteAll(got);
					}
					usleep(10000);
				}
			});
			return true;
		}
		void Leave()
		{
			if (!reader.joinable()) return;
			stop = true;
			reader.join();
			z.Disconnect();
		}
		void Send(int16 opcode, const void* data, int size) { std::lock_guard<std::mutex> l(m); z.Send(opcode, data, size); }
		void Speak(const std::string& text) { std::lock_guard<std::mutex> l(m); SendChat(z, name, 8, "", text); }
		void Follow(const Player& leader)	// GroupFollow: leader[30], invited[30]
		{
			unsigned char gf[60];
			memset(gf, 0, sizeof(gf));
			strncpy((char*)gf, leader.name.c_str(), 29);
			strncpy((char*)gf + 30, name.c_str(), 29);
			Send((int16)0x4220, gf, sizeof(gf));
		}
		void Quit()	// GroupDisband_Struct: who leaves[15]
		{
			unsigned char gq[60];
			memset(gq, 0, sizeof(gq));
			strncpy((char*)gq, name.c_str(), 14);
			Send((int16)0x4420, gq, sizeof(gq));
		}
		// what the zone said of the group since the last call: "+Name " joins, "-Name " leaves, "over " no group any more
		std::string Heard(const std::string& until, int ms)
		{
			long end = NowMs() + ms;
			std::string h;
			do
			{
				usleep(50000);
				std::lock_guard<std::mutex> l(m);
				h = heard;
			} while (NowMs() < end && (until.empty() || h.find(until) == std::string::npos));
			std::lock_guard<std::mutex> l(m);
			h = heard;
			heard.clear();
			return h.empty() ? "nothing" : h;
		}
	private:
		EqSession z;
		std::thread reader;
		std::mutex m;
		std::atomic<bool> stop;
		std::string heard;
	};

	// A player who joins a group leaves its own: it stayed in both, only one was told when it left the zone, and the next
	// kill of the other followed its address into freed memory (the zone crashed). And a group ended in another zone is
	// ended here too: with <a> in another zone than <b>, both in one group already, whoever then joins <b> must not find <a>.
	int GroupTest(const std::string& host, const std::string& pass, const std::string& ua, const std::string& ub, const std::string& uc)
	{
		Player a, b, c;
		if (!a.Enter(host, pass, ua) || !b.Enter(host, pass, ub) || !c.Enter(host, pass, uc))
			return 1;
		std::string h, h2;
		auto has = [](const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; };
		if (a.st.zone != b.st.zone)
		{
			b.Heard("", 500); c.Heard("", 0);
			a.Quit();
			h = b.Heard("over ", 5000);
			Step(has(h, "over "), "group ended elsewhere", b.name + " heard: " + h);
			usleep(1500000);	// (the servers' own word follows by World)
			c.Follow(b);
			h = c.Heard("+" + b.name + " ", 5000);
			h += c.Heard("", 1000);
			// (the space: Qcibot is also the beginning of Qcibottwo)
			Step(has(h, "+" + b.name + " ") && !has(h, "+" + a.name + " "), "no ghost of it", c.name + " joined " + b.name + " and heard: " + h);
			return failures ? 1 : 0;
		}
		b.Follow(a);
		h = a.Heard("+" + b.name + " ", 5000);
		Step(has(h, "+" + b.name + " "), "a group of two", a.name + " heard: " + h);
		b.Heard("", 500);
		b.Follow(c);
		h = a.Heard("over ", 5000);
		Step(has(h, "over ") || has(h, "-" + b.name + " "), "it joins another", a.name + ", left behind, heard: " + h);
		h = c.Heard("+" + b.name + " ", 5000);
		h2 = b.Heard("+" + c.name + " ", 5000);
		Step(has(h, "+" + b.name + " ") && has(h2, "+" + c.name + " "), "and is in that one", c.name + " heard: " + h + "; " + b.name + ": " + h2);
		if (failures)
		{
			// the one who left first, then the others one by one: a zone that has b in two groups would crash otherwise
			a.Leave(); usleep(5000000); c.Leave(); usleep(5000000); b.Leave();
			return 1;
		}
		b.Leave();
		h = c.Heard("over ", 60000);
		Step(has(h, "over ") || has(h, "-" + b.name + " "), "it leaves the game", c.name + " heard: " + h);
		c.Heard("", 200);
		c.Speak("anybody?");
		h = c.Heard("said ", 5000);
		Step(has(h, "said "), "the zone answers", c.name + " heard: " + h);
		return failures ? 1 : 0;
	}

	const char* ClassName(int c)
	{
		static const char* n[] = { "?", "warrior", "cleric", "paladin", "ranger", "shadowknight", "druid", "monk", "bard",
		                           "rogue", "shaman", "necromancer", "wizard", "magician", "enchanter" };
		return c >= 0 && c < 15 ? n[c] : "?";
	}

	const char* RaceName(int r)
	{
		static const char* n[] = { "?", "human", "barbarian", "erudite", "wood elf", "high elf", "dark elf", "half elf", "dwarf",
		                           "troll", "ogre", "halfling", "gnome" };
		return r >= 0 && r < 13 ? n[r] : r == 128 ? "iksar" : "?";
	}

	// ---- hunt: a bot that hunts alone (bots milestone 2, docs/bots-design.md 9) ----
	// A state machine, one decision line per change (as walk):
	//   Seek     closest prey near the camp: "a_"/"an_" NPC, small enough, nobody on it, not a guard
	//   Consider ask the zone (OP_Consider): never attack an NPC that cons amiable or better
	//   Approach walk to it; Fight: target + auto-attack; Loot: every item of its corpse
	//   Rest     sit until healed (under 90 % HP before a pull, and a short sit after each fight); stand on aggro
	//   Flee     back to the camp under 20 % HP while the prey is still healthy
//   Avoid    (Seek/Rest) a mob 3+ levels above us (a named: 1+) within 100: walk away; prey near one, or behind one, is left alone
//   Recover  its own corpse, when one lies in the zone: walk to it and loot it. A try that fails (killed on the
//            way, out of reach) is made again five minutes later; after two the bot gives the corpse up and asks
//            for help on OOC (milestone 7).
//   It eats and drinks from its packs when the zone says it is getting hungry (a famished player heals nothing).
//   Out of food or drink (or every EQBOT_TOWN_EVERY minutes), with EQBOT_TOWN set: a trip to town between two
//   lives (TownTrip, milestone 5): sell the packs, buy drink and food, come back.
	// A bot that is hit fights back whatever it was doing. Killed: it logs, waits, and logs in again
	// (the zone sends it to its bind point). Spells: Minor Healing on self when a gem holds it.

	struct Mobile { std::string name; int level; float x, y, z; int hp; bool alive; bool touched = false; int anim = 0, heading = 0; long seen = 0; int cls = 0; bool lost = false; };	// touched: a player other than us hit it; anim, heading, seen: its last position update; cls: a player's class; lost: not where we thought, until the zone tells of it again

	struct HuntStats
	{
		int kills, loots, items, deaths, hitsDealt, damageDealt, hitsTaken, damageTaken, refused, recovered, equipped, assists, casts, throughWall;
		long expGained;
		bool campSet;	// the camp is where the first life began: the bot goes back there after a death
		float campX, campY, campZ, campRadius;	// campRadius: how far from there its prey may be
		int itemsAtTown = 0;	// `items` at the last trip to town
		int specials = 0;	// kicks and the like
		bool homeSet = false;
		float homeX = 0, homeY = 0, homeZ = 0;	// where we are bound, when it is in the camp's zone
		std::set<std::string> emptiedCorpses;	// our own corpses already looted
		std::map<std::string, int> corpseItems;	// what each of our corpses holds: the one with our equipment first
		std::string campZone;	// the zone of the camp: a bot that wakes up in another one stops there (world.py walks it back)
		bool elsewhere = false;
		std::vector<std::pair<float, float> > zoneLines;	// where the zone tried to send us elsewhere
		bool sayDeath;	// died: say so to the group once back
		std::map<int, int> corpseFood, corpseDrink;	// the food and drink left on our last corpse that had some
		std::map<std::string, int> corpseFailures;	// tries at each corpse that ended badly (killed on the way, out of reach)
		std::map<std::string, long> corpseRetryAt;	// not before: the next try
		std::string helpCorpse;	// given up after two tries: ask for help on OOC (milestone 7)
		float helpX, helpY;
		bool wantTown;	// out of food or drink: go to town (EQBOT_TOWN), sell, buy, come back
		long lastTown;
		int townTrips;
		std::map<std::pair<std::string, int>, long> buffUntil;	// the buffs we cast, by who has them and spell, and until when they last (a death takes them)
		int caution = 0, easyKills = 0;	// levels below its own a bot looks for its prey: one more after each lost fight, one less after ten won with half its health
		HuntStats() : kills(0), loots(0), items(0), deaths(0), hitsDealt(0), damageDealt(0), hitsTaken(0), damageTaken(0),
		              refused(0), recovered(0), equipped(0), assists(0), casts(0), throughWall(0), expGained(0), campSet(false), campX(0), campY(0), campZ(0), campRadius(800), sayDeath(false),
		              wantTown(false), lastTown(0), townTrips(0), helpX(0), helpY(0) {}
	};

	// Where our corpses lie and what they hold, from one session to the next (EQBOT_CORPSES: a file, a line for each death or
	// corpse emptied: zone, x, y, things on it). A bot that died naked left empty corpses beside the one with its equipment,
	// and at the next login went for any of them.
	void NoteCorpse(const std::string& zone, float x, float y, int holds)
	{
		FILE* f = getenv("EQBOT_CORPSES") ? fopen(getenv("EQBOT_CORPSES"), "a") : 0;
		if (!f) return;
		fprintf(f, "%s %.0f %.0f %d\n", zone.c_str(), x, y, holds);
		fclose(f);
	}

	// What the corpse at that place holds: the last note within a few steps of it (we may have moved since our last
	// position), -1 when there is none.
	int CorpseHolds(const std::string& zone, float x, float y)
	{
		FILE* f = getenv("EQBOT_CORPSES") ? fopen(getenv("EQBOT_CORPSES"), "r") : 0;
		int holds = -1;
		if (!f) return holds;
		char z[64];
		float nx, ny;
		int n;
		while (fscanf(f, "%63s %f %f %d", z, &nx, &ny, &n) == 4)
			if (zone == z && fabsf(nx - x) < 12 && fabsf(ny - y) < 12)
				holds = n;
		fclose(f);
		return holds;
	}

	// Items of the bulk inventory sent at zone-in: slot -> Item_Struct bytes.
	std::map<int, std::vector<unsigned char> > InventoryItems(const std::vector<unsigned char>& packet)
	{
		std::map<int, std::vector<unsigned char> > items;
		if (packet.size() < 3)
			return items;
		int count = packet[0] | (packet[1] << 8);
		std::vector<unsigned char> raw = Inflate(std::vector<unsigned char>(packet.begin() + 2, packet.end()), 200000);
		if (count <= 0 || raw.size() % count)
			return items;
		size_t rec = raw.size() / count;	// int16 opcode + Item_Struct
		for (int i = 0; i < count && rec >= 140; i++)
		{
			const unsigned char* it = &raw[i * rec + 2];
			int slot = (short)(it[134] | (it[135] << 8));
			items[slot] = std::vector<unsigned char>(it, it + rec - 2);
		}
		return items;
	}

	// The packs (22-29) and what is in bags (250-329): what the zone lets us eat, drink or sell. The
	// cursor's bag (330-339) and the bank (2000 on) are in the inventory too, out of reach.
	bool InPacks(int slot) { return (slot >= 22 && slot <= 29) || (slot >= 250 && slot <= 329); }

	// Puts on what lies in the packs and fits an empty worn slot (after looting our corpse), as a player
	// does: pack -> cursor (slot 0) -> worn slot. Weapons first in the primary hand.
	// Can this class and race wear the item (Item_Struct: type at 129, classes at 208, races at 212, one
	// bit each from class 1 and race 1; an iksar is race 13 there)? The zone refuses the others and the
	// item stays on the cursor.
	bool CanWear(const unsigned char* it, size_t size, int cls, int race)
	{
		if (size < 214 || it[129] != 0 || cls < 1 || cls > 16)
			return false;
		if (race == 128) race = 13;
		if (race < 1 || race > 16)
			return false;
		int classes = it[208] | (it[209] << 8), races = it[212] | (it[213] << 8);
		return (classes & (1 << (cls - 1))) && (races & (1 << (race - 1)));
	}

	// May the item go in this worn slot? Its slot mask says so, and the primary hand (13) takes weapons
	// only (damage at 191): with a Lightstone there the zone never swings for us, fists included.
	bool FitsSlot(const unsigned char* it, size_t size, int to)
	{
		if (size < 192)
			return false;
		uint32_t slots = it[136] | (it[137] << 8) | (it[138] << 16) | ((uint32_t)it[139] << 24);
		return (slots & (1u << to)) && (to != 13 || (signed char)it[191] > 0);
	}

	// Pack slot -> cursor -> worn slot, the two moves a player makes.
	void Wear(EqSession& z, int from, int to)
	{
		uint32_t a[3] = { (uint32_t)from, 0, 0 }, b[3] = { 0, (uint32_t)to, 0 };
		z.Send((int16)0x2c21, a, sizeof(a));	// OP_MoveItem: pick up
		z.Send((int16)0x2c21, b, sizeof(b));	// put on
	}

	// OP_WearChange, which the client sends when it changes what shows on its model (the zone relays it
	// and does nothing else): without it the others keep seeing what we wore when they met us.
	// it: the item now in inventory slot `to`, 0 when the slot was emptied.
	void ShowWorn(EqSession& z, int me, int to, const unsigned char* it)
	{
		static const int kShown[9] = { 2, 17, 7, 10, 12, 18, 19, 13, 14 };	// Spawn_Struct equipment[]: head, chest, arms, bracer, hands, legs, feet, primary, secondary
		for (int w = 0; w < 9; w++)
		{
			if (kShown[w] != to)
				continue;
			unsigned char c[16];
			memset(c, 0, sizeof(c));
			c[0] = me & 0xff; c[1] = me >> 8;
			c[4] = (unsigned char)w;
			if (it)
				c[5] = w >= 7 ? (strnlen((const char*)it + 95, 6) >= 3 ? (unsigned char)atoi((const char*)it + 97) : 0) : it[197];	// weapons: the number of the IT model
			z.Send((int16)0x9220, c, sizeof(c));
		}
	}

	// The worn slots, in the order we fill them: weapons first.
	static const int kWearOrder[] = { 13, 14, 11, 2, 17, 18, 19, 7, 12, 6, 8, 20, 5, 1, 4, 3, 9, 10, 15, 16, 21 };

	// What a player sees when inspecting us: slot -> item name and icon.
	typedef std::map<int, std::pair<std::string, int> > Gear;

	void NoteGear(Gear& gear, int slot, const unsigned char* it)
	{
		gear[slot] = std::make_pair(std::string((const char*)it, strnlen((const char*)it, 31)), it[132] | (it[133] << 8));
	}

	// OP_InspectAnswer, as a Trilogy client fills it (taken from one): the inspector's id, ours, 22 item
	// names of 32 bytes by inventory slot, 22 icons (-1: nothing there), 288 bytes of text. The zone only
	// relays the request: without this answer the inspector's window never opens.
	void AnswerInspect(EqSession& z, int inspector, int me, const Gear& gear)
	{
		unsigned char a[1044];
		memset(a, 0, sizeof(a));
		a[0] = inspector & 0xff; a[1] = inspector >> 8;
		a[4] = me & 0xff; a[5] = me >> 8;
		memset(a + 712, 0xff, 44);
		for (Gear::const_iterator g = gear.begin(); g != gear.end(); ++g)
		{
			if (g->first < 1 || g->first > 21)
				continue;
			memcpy(a + 8 + 32 * g->first, g->second.first.c_str(), g->second.first.size());
			a[712 + 2 * g->first] = g->second.second & 0xff;
			a[713 + 2 * g->first] = g->second.second >> 8;
		}
		z.Send((int16)0xb620, a, sizeof(a));
	}

	// worn: the slots taken afterwards (what the inventory had there and what we put on); gear: what is in them.
	// stowedTo: the pack slot what lay on the cursor went to (0: none); a bag's contents then moved from
	// 330-339 to that pack's slots.
	int EquipFromPacks(EqSession& z, const std::string& charname, const std::string& zone, const std::vector<unsigned char>& inventory, int cls, int race, int me, std::set<int>& worn, Gear& gear, int& stowedTo)
	{
		std::map<int, std::vector<unsigned char> > items = InventoryItems(inventory);
		if (getenv("EQBOT_VERBOSE"))
			for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end(); ++i)
				printf("       item slot=%d nr=%d size=%d slots=0x%08x\n", i->first, i->second[130] | (i->second[131] << 8), (int)i->second.size(),
				       i->second[136] | (i->second[137] << 8) | (i->second[138] << 16) | ((unsigned)i->second[139] << 24));
		// What lies on the cursor (looted with the packs full) goes to a free pack slot, as a player puts it
		// away: the cursor is the way to the worn slots, and what is in a bag there is neither eaten nor sold
		stowedTo = 0;
		for (int f = 22; f <= 29 && items.count(0) && !stowedTo; f++)
		{
			if (items.count(f))
				continue;
			MoveItem(z, kCursor, (uint32_t)f);
			std::vector<Packet*> got = z.Poll(300);
			DeleteAll(got);
			BotLog(charname, zone, "action=Stow item=%d to=%d", items[0].size() > 131 ? items[0][130] | (items[0][131] << 8) : 0, f);
			items[f] = items[0];
			items.erase(0);
			for (int k = 0; k < 10; k++)
				if (items.count(330 + k))
				{
					items[250 + (f - 22) * 10 + k] = items[330 + k];
					items.erase(330 + k);
				}
			stowedTo = f;
		}
		const int* order = kWearOrder;
		const size_t orderCount = sizeof(kWearOrder) / sizeof(kWearOrder[0]);
		int moved = 0;
		// what an earlier version put in the primary hand and is no weapon: to the other hand or a pack
		if (items.count(13) && !FitsSlot(&items[13][0], items[13].size(), 13))
		{
			int to = !items.count(14) && FitsSlot(&items[13][0], items[13].size(), 14) ? 14 : 0;
			for (int f = 22; f <= 29 && !to; f++)
				if (!items.count(f))
					to = f;
			uint32_t pick[3] = { 13, 0, 0 }, drop[3] = { 0, (uint32_t)to, 0 }, destroy[3] = { 0, 0xFFFFFFFFu, 0 };
			if (!to && items.count(0))
				z.Send((int16)0x2c21, destroy, sizeof(destroy));	// no room anywhere: what lies on the cursor goes
			z.Send((int16)0x2c21, pick, sizeof(pick));
			if (to)
				z.Send((int16)0x2c21, drop, sizeof(drop));	// else it stays on the cursor
			std::vector<Packet*> got = z.Poll(300);
			DeleteAll(got);
			BotLog(charname, zone, "action=Unequip item=%d from=13 to=%d why=no weapon", items[13][130] | (items[13][131] << 8), to);
			items[to] = items[13];
			items.erase(13);
			ShowWorn(z, me, 13, 0);
			if (to == 14)
				ShowWorn(z, me, 14, &items[14][0]);
		}
		for (int from = 22; from <= 29; from++)
		{
			if (!items.count(from))
				continue;
			const std::vector<unsigned char> it = items[from];
			if (!CanWear(&it[0], it.size(), cls, race))
				continue;
			for (size_t k = 0; k < orderCount; k++)
			{
				int to = order[k];
				if (!FitsSlot(&it[0], it.size(), to) || items.count(to))
					continue;
				Wear(z, from, to);
				std::vector<Packet*> got = z.Poll(300);
				DeleteAll(got);
				items[to] = it;
				if (it.size() >= 198)
					ShowWorn(z, me, to, &it[0]);
				BotLog(charname, zone, "action=Equip item=%d from=%d to=%d", it[130] | (it[131] << 8), from, to);
				moved++;
				break;
			}
		}
		// a better weapon in the packs or their bags (bought in town, looted) takes the place of the one in hand
		for (int from = 22; from <= 329; from++)
		{
			if (from == 30) from = 250;
			if (!items.count(from) || !items.count(13) || !CanWear(&items[from][0], items[from].size(), cls, race) || !FitsSlot(&items[from][0], items[from].size(), 13))
				continue;
			float had = WeaponPower(&items[13][0], items[13].size()), has = WeaponPower(&items[from][0], items[from].size());
			if (!had || has < had * 1.1f)	// (0: a weapon for both hands, left as it is)
				continue;
			Wear(z, from, 13);
			MoveItem(z, kCursor, (uint32_t)from);	// the old one, on the cursor now
			std::vector<Packet*> got = z.Poll(300);
			DeleteAll(got);
			std::swap(items[13], items[from]);
			if (items[13].size() >= 198)
				ShowWorn(z, me, 13, &items[13][0]);
			BotLog(charname, zone, "action=Equip item=%d from=%d to=13 power=%.0f>%.0f", items[13][130] | (items[13][131] << 8), from, had, has);
			moved++;
		}
		for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end(); ++i)
			if (i->first >= 1 && i->first <= 21)
			{
				worn.insert(i->first);
				if (i->second.size() >= 134)
					NoteGear(gear, i->first, &i->second[0]);
			}
		return moved;
	}

	// The zone's collision map (EQBOT_MAPS: the directory of the server's .map files): with it a bot stays on
	// the ground and goes round what stands in the way; without, it walks straight.
	bool LoadZoneMap(BotMap& map, const std::string& zone)
	{
		return getenv("EQBOT_MAPS") && map.Load(std::string(getenv("EQBOT_MAPS")) + "/" + zone + ".map");
	}

	// A player's z is above the ground it stands on: 4.5 units for a high elf (seen from a client), taken by size here.
	float ZAbove(int race) { return race == 9 || race == 10 ? 6.0f : race == 8 || race == 11 || race == 12 ? 3.0f : 4.5f; }

	// A town's guard or merchant, by its name. Not a guardian: that is a monster (Spore_Guardian, taken for
	// a guard, killed seven bots in an hour: they never kept away from it).
	bool IsTownsfolkName(const std::string& n)
	{
		std::string l = n;
		for (size_t i = 0; i < l.size(); i++)
			l[i] = tolower(l[i]);
		if (l.find("merchant") != std::string::npos)
			return true;
		if (MonsterGuard(n))
			return false;
		for (size_t at = l.find("guard"); at != std::string::npos; at = l.find("guard", at + 1))
			if (l.compare(at, 8, "guardian") != 0)
				return true;
		return false;
	}

	// the bots' characters (createbots): Bot and two letters
	bool IsBotName(const std::string& n)
	{
		return n.size() == 5 && n.compare(0, 3, "Bot") == 0 && islower((unsigned char)n[3]) && islower((unsigned char)n[4]);
	}

	bool IsPreyName(const std::string& n)
	{
		return CommonName(n.c_str()) && !IsTownsfolkName(n);
	}

	struct ZoneLine { std::string zone, target; float x, y, z, range, minv, maxv; int mode; };

	std::vector<ZoneLine> LoadZoneLines(const std::string& path)
	{
		std::vector<ZoneLine> out;
		FILE* f = fopen(path.c_str(), "r");
		if (!f) return out;
		char zone[64], target[64];
		ZoneLine l;
		while (fscanf(f, "%63s %f %f %f %f %d %f %f %63s", zone, &l.x, &l.y, &l.z, &l.range, &l.mode, &l.minv, &l.maxv, target) == 9)
		{
			l.zone = zone;
			l.target = target;
			out.push_back(l);
		}
		fclose(f);
		return out;
	}

	// TERM: the hunter logs out where it stands, as a player closing the game, and says its totals. A second
	// one kills it.
	volatile sig_atomic_t g_leave = 0;
	void OnTerm(int) { g_leave = 1; }
	void HearTerm()
	{
		struct sigaction leave;
		memset(&leave, 0, sizeof(leave));
		leave.sa_handler = OnTerm;
		leave.sa_flags = SA_RESETHAND;
		sigaction(SIGTERM, &leave, 0);
	}

	// One life: from zone-in to death or the deadline. Returns false when the login failed.
	bool HuntLife(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	              long deadline, HuntStats& hs, bool& died, bool& relog)
	{
		died = false;
		relog = false;
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
		{
			BotLog(charname, "-", "action=Login result=failed");
			return false;
		}
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		float meX = 0, meY = 0, meZ = 0;
		if (pp.size() >= 2420) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); memcpy(&meZ, &pp[2416], 4); }
		if (!hs.campSet)
		{
			// the camp: EQBOT_CAMP (<zone> or <zone>:x,y,z[,radius]), else where we are bound when it is this zone, else
			// here. Not simply where the session began: a permanent bot begins where the last one ended, and its
			// camp went from place to place, across the zone from the guards and the merchants.
			hs.campX = meX; hs.campY = meY; hs.campZ = meZ; hs.campSet = true;
			hs.campZone = st.zone;
			if (pp.size() >= 3876 && std::string((const char*)&pp[2844], strnlen((const char*)&pp[2844], 20)) == st.zone)
			{
				float b[3];
				memcpy(&b[0], &pp[3832], 4); memcpy(&b[1], &pp[3852], 4); memcpy(&b[2], &pp[3872], 4);	// y, x, z
				if (b[0] || b[1])
				{
					hs.campX = hs.homeX = b[1]; hs.campY = hs.homeY = b[0]; hs.campZ = hs.homeZ = b[2];
					hs.homeSet = true;
				}
			}
			if (const char* camp = getenv("EQBOT_CAMP"))
			{
				char zone[32] = "";
				float x, y, z, r;
				int n = sscanf(camp, "%31[^:]:%f,%f,%f,%f", zone, &x, &y, &z, &r);
				if (n >= 1) hs.campZone = zone;
				if (n >= 4) { hs.campX = x; hs.campY = y; hs.campZ = z; }
				if (n == 5 && r >= 50) hs.campRadius = r;	// the upper floor of a dungeon
			}
		}
		float campX = hs.campX, campY = hs.campY, campZ = hs.campZ;
		const float campRadius = hs.campRadius;
		float roamX = campX, roamY = campY;
		int myLevel = pp.size() > 60 ? pp[60] : 1;
		int myHp = 100, myMaxHp = 0;	// percent; unknown until the zone sends our HP
		bool knockedOut = false;	// at 0 HP or less: unconscious, as the client is (death comes at -10)
		long downSince = 0;
		long myExp = -1;
		// the spells (setup-accounts.sh scribes the first one; the others are bought in town): the book at 1878, the gems at 2390
		const int myClass = pp.size() > 58 ? pp[58] : 0;
		const bool cleric = myClass == 2, wizard = myClass == 12;	// (the others fight, and cast besides)
		auto forgetBuffs = [&](const std::string& who) {
			for (std::map<std::pair<std::string, int>, long>::iterator it = hs.buffUntil.begin(); it != hs.buffUntil.end();)
				if (it->first.first == who) hs.buffUntil.erase(it++);
				else ++it;
		};
		std::set<int> book;
		int freePage = -1, gems[8];
		for (int k = 0; k < 256 && pp.size() >= 2406; k++)
		{
			int sp = pp[1878 + k * 2] | (pp[1879 + k * 2] << 8);
			if (sp && sp != 0xffff) book.insert(sp);
			else if (freePage < 0) freePage = k;
		}
		for (int g = 0; g < 8; g++)
			gems[g] = pp.size() >= 2406 ? pp[2390 + g * 2] | (pp[2391 + g * 2] << 8) : 0xffff;
		int healGem = -1, nukeGem = -1;
		const BotSpell *heal = 0, *nuke = 0;	// what is in those gems
		std::map<int, int> buffGems;	// spell -> gem
		std::vector<std::pair<int, const BotSpell*> > toMemorize;	// gem, spell
		// Dying empties the gems, not the book: a player memorizes again before the next fight. (Half of the population
		// fought without its heal, and died with all its mana.)
		auto prepareGems = [&]() {
			std::vector<const BotSpell*> hold = SpellsToHold(myClass, myLevel, book);
			std::set<int> kept;
			healGem = nukeGem = -1; heal = nuke = 0;
			buffGems.clear(); toMemorize.clear();
			auto ready = [&](const BotSpell* sp, int g) {
				if (sp->line == kLineHeal) { heal = sp; healGem = g; }
				else if (sp->line == kLineNuke) { nuke = sp; nukeGem = g; }
				else buffGems[sp->id] = g;
			};
			for (size_t k = 0; k < hold.size(); k++)
				for (int g = 0; g < 8; g++)
					if (gems[g] == hold[k]->id && !kept.count(g)) { kept.insert(g); ready(hold[k], g); hold[k] = 0; break; }
			for (size_t k = 0; k < hold.size(); k++)
				for (int g = 0; g < 8 && hold[k]; g++)
					if (!kept.count(g)) { kept.insert(g); toMemorize.push_back(std::make_pair(g, hold[k])); hold[k] = 0; }
		};
		prepareGems();
		long memorizeSince = 0;
		int myMana = pp.size() >= 72 ? (short)(pp[70] | (pp[71] << 8)) : 0, maxMana = myMana;
		long castUntil = 0, castReady = 0, lastManaRise = 0;	// casting until, and the gems lit again from
		if (pp.size() >= 68) { uint32_t e; memcpy(&e, &pp[64], 4); myExp = e; }
		std::map<int, Mobile> mobs;
		std::vector<SpawnInfo> spawns = DecodeSpawns(st.spawnPackets);
		for (size_t i = 0; i < st.newSpawnPackets.size(); i++)
		{
			std::vector<unsigned char> d = st.newSpawnPackets[i];
			Decrypt(d, 0, 0x65e7, 9, 13, false);
			spawns.push_back(ParseSpawn(&d[4]));
		}
		// our own corpses still in the zone: "<name>'s corpse<n>" (or with an underscore)
		std::map<int, Mobile> myCorpses;
		std::map<int, Mobile> players;	// other players (group members among them), by spawn id
		auto addPlayer = [&](const SpawnInfo& si) {
			if (si.npc != 0 || si.name == charname || si.name.find("corpse") != std::string::npos)
				return;
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
				if (it->second.name == si.name) { players.erase(it); break; }	// logged in again: a new id
			mobs.erase(si.id);	// the id of a monster long dead: its moves went to that one, and the player stood still for us
			players[si.id] = Mobile{ si.name, si.level, si.x, si.y, si.z, 100, true };
			players[si.id].cls = si.cls;
		};
		if (pp.empty())
			Anomaly(charname, st.zone, "no_profile", "why=zone_sent_no_player_profile");
		for (size_t i = 0; i < spawns.size(); i++)
		{
			const SpawnInfo& si = spawns[i];
			CheckSpawn(charname, st.zone, si);
			if (si.npc == 1)
				(mobs[si.id] = Mobile{ si.name, si.level, si.x, si.y, si.z, 100, true }).cls = si.cls;
			else if (si.name.compare(0, charname.size() + 2, charname + "'s") == 0 && !hs.emptiedCorpses.count(si.name))
			{
				int holds = CorpseHolds(st.zone, si.x, si.y);
				BotLog(charname, "-", "action=SeeCorpse name=%s at=%.0f,%.0f holds=%d", si.name.c_str(), si.x, si.y, holds);
				if (!holds)
				{
					hs.emptiedCorpses.insert(si.name);
					continue;
				}
				if (holds > 0) hs.corpseItems[si.name] = holds;
				myCorpses[si.id] = Mobile{ si.name, si.level, si.x, si.y, si.z, 100, true };
			}
			else
				addPlayer(si);
		}
		// group (milestone 3): a leader invites EQBOT_INVITE; a member (EQBOT_ROLE=member) never pulls
		std::vector<std::string> invitees;
		if (getenv("EQBOT_INVITE"))
		{
			std::string l = getenv("EQBOT_INVITE");
			for (size_t a = 0, b; a < l.size(); a = b + 1)
			{
				b = l.find(',', a);
				if (b == std::string::npos) b = l.size();
				if (b > a) invitees.push_back(l.substr(a, b - a));
			}
		}
		const bool bornMember = getenv("EQBOT_ROLE") && std::string(getenv("EQBOT_ROLE")) == "member";
		// The living world (EQBOT_LFG): a hunter becomes a member when somebody it accepts invites it, a player or, at a
		// camp for groups (EQBOT_PARTY=<size>), another hunter, and hunts on its own again once it is out of the group.
		const bool joins = getenv("EQBOT_LFG") && !bornMember && invitees.empty();
		const int party = joins && getenv("EQBOT_PARTY") ? atoi(getenv("EQBOT_PARTY")) : 0;
		// A camp too hard for one (EQBOT_PARTY_CAMP=x,y,z, from level EQBOT_PARTY_LEVEL): the group forms at everyone's camp,
		// goes there once it is full, and comes back when only one is left
		const int partyLevel = getenv("EQBOT_PARTY_LEVEL") ? atoi(getenv("EQBOT_PARTY_LEVEL")) : 1;
		float partyX = 0, partyY = 0, partyZ = 0;
		const bool partyCamp = party > 1 && getenv("EQBOT_PARTY_CAMP") && sscanf(getenv("EQBOT_PARTY_CAMP"), "%f,%f,%f", &partyX, &partyY, &partyZ) == 3;
		bool atParty = false;
		bool member = bornMember;
		long leaderLostAt = 0;
		long mergedAt = -100000;	// when we left our pair for a larger group
		std::map<std::string, int> healedLast;	// who we healed in this fight, and their health then
		std::map<std::string, long> strayAt;	// leader: since when a member is out of sight
		bool grouped = false, following = true, leaderNext = false;	// (the next member the zone names is the leader)
		std::string leaderName;
		std::set<std::string> members, medding;	// group members but us; who said "oom"
		std::map<std::string, long> lastInvite;
		std::map<std::string, int> invited;	// how many times in vain
		auto playerByName = [&](const std::string& n) -> int {
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
				if (it->second.name == n) return it->first;
			return 0;
		};
		BotLog(charname, st.zone, "action=EnterZone id=%d level=%d npcs=%d corpses=%d items=%d camp=%.0f,%.0f,%.0f", st.myId, myLevel, (int)mobs.size(),
		       (int)myCorpses.size(), (int)InventoryItems(st.inventory).size(), campX, campY, campZ);
		if (st.zone != hs.campZone)
		{
			// dead and bound in another zone, or a trip to town that went wrong
			BotLog(charname, st.zone, "action=Elsewhere camp=%s", hs.campZone.c_str());
			hs.elsewhere = true;
			z.Disconnect();
			return true;
		}
		int carried = (int)InventoryItems(st.inventory).size();
		const int myRace = pp.size() > 57 ? pp[56] | (pp[57] << 8) : 0;
		std::set<int> worn;
		Gear gear;
		int stowedTo = 0;
		int equipped = EquipFromPacks(z, charname, st.zone, st.inventory, myClass, myRace, st.myId, worn, gear, stowedTo);
		// the scrolls bought in town go into the book, as a player does it: on the cursor, then on a free page
		{
			std::map<int, std::vector<unsigned char> > items = InventoryItems(st.inventory);
			int scribed = 0;
			for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end() && freePage >= 0; ++i)
			{
				int spell = InPacks(i->first) && i->first != stowedTo ? ScrollSpell(&i->second[0], i->second.size()) : 0;
				if (!spell || !WantsScroll(myClass, myLevel, book, spell))
					continue;
				MoveItem(z, (uint32_t)i->first, kCursor);
				uint32_t m[3] = { (uint32_t)freePage, (uint32_t)spell, 0 };	// MemorizeSpell_Struct: page, spell, 0: into the book
				z.Send((int16)0x8221, m, sizeof(m));
				std::vector<Packet*> got = z.Poll(300);
				DeleteAll(got);
				BotLog(charname, st.zone, "action=Scribe spell=%s page=%d", FindSpell(myClass, spell)->name, freePage);
				book.insert(spell);
				scribed++;
				for (freePage++; freePage < 256; freePage++)
				{
					int sp = pp[1878 + freePage * 2] | (pp[1879 + freePage * 2] << 8);
					if (!sp || sp == 0xffff) break;
				}
				if (freePage >= 256) freePage = -1;
			}
			if (scribed)
				prepareGems();
		}
		// without its equipment (on a corpse out of reach) a bot loses to anything near its level: it hunts small prey
		// where it is bound, near the guards, not at a camp of its level (world.py reads the count too)
		auto settle = [&]() {
			bool bare = !Equipped(myLevel, worn.size(), worn.count(13) > 0) && hs.homeSet;	// (a bot that lost nothing wears 12 to 15 things)
			campX = bare ? hs.homeX : hs.campX; campY = bare ? hs.homeY : hs.campY; campZ = bare ? hs.homeZ : hs.campZ;
			if (atParty) { campX = partyX; campY = partyY; campZ = partyZ; }
			roamX = campX; roamY = campY;
			BotLog(charname, st.zone, "action=Worn count=%d camp=%.0f,%.0f,%.0f", (int)worn.size(), campX, campY, campZ);
		};
		settle();
		// food and drink in the inventory (item type 14 / 15): slot -> what is left of the stack. The real
		// client eats and drinks by itself when it gets hungry; famished, a player regenerates nothing
		std::map<int, int> food, drink;
		{
			std::map<int, std::vector<unsigned char> > items = InventoryItems(st.inventory);
			for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end(); ++i)
			{
				// what was in the cursor's bag is now in the pack it went to
				int slot = stowedTo && i->first >= 330 && i->first <= 339 ? 250 + (stowedTo - 22) * 10 + i->first - 330 : i->first;
				if (i->second.size() < 220 || !InPacks(slot))
					continue;
				int type = i->second[194], left = (signed char)i->second[218];
				if (type == 14 && left > 0) food[slot] = left;
				if (type == 15 && left > 0) drink[slot] = left;
			}
		}
		long lastConsume = 0;
		bool saidHungry = false, packsFull = false;
		int pendingType = 0, pendingSlot = 0, pendingLevel = 0;	// the last thing eaten: did the level rise?
		auto consume = [&](std::map<int, int>& stock, int type, const char* what, int level) {
			if (stock.empty())
			{
				if (!saidHungry)
					BotLog(charname, st.zone, "action=Hungry why=no_%s level=%d", what, level);
				saidHungry = true;
				// a town to shop in (EQBOT_TOWN), nothing waiting on a corpse, and no trip in the last 20 minutes
				if (getenv("EQBOT_TOWN") && hs.corpseFood.empty() && hs.corpseDrink.empty() && (!hs.lastTown || NowMs() - hs.lastTown > 1200000))
					hs.wantTown = true;
				return;
			}
			unsigned char b[16];	// Consume_Struct: slot, 0xffffffff (the client did it by itself), 4 bytes, type
			memset(b, 0, sizeof(b));
			int slot = stock.begin()->first;
			b[0] = slot & 0xff; b[1] = (slot >> 8) & 0xff;
			b[4] = b[5] = b[6] = b[7] = 0xff;
			b[12] = (unsigned char)type;
			z.Send((int16)0x5621, b, sizeof(b));	// OP_ConsumeFoodDrink
			int left = --stock.begin()->second;
			BotLog(charname, st.zone, "action=Consume what=%s slot=%d left=%d level=%d", what, slot, left, level);
			if (left <= 0)
				stock.erase(stock.begin());
			lastConsume = NowMs();
			pendingType = type; pendingSlot = slot; pendingLevel = level;
		};
		hs.equipped += equipped;

		enum State { Seek, Consider, Approach, Fight, Loot, Rest, Flee, Dead, Recover } state = Seek;
		const char* names[] = { "Seek", "Consider", "Approach", "Fight", "Loot", "Rest", "Flee", "Dead", "Recover" };
		float fleeX = 0, fleeY = 0;
		int fleeTo = 0;	// the player we run to, 0: just away
		long recoverSentAt = 0;
		std::vector<std::pair<float, float> >& zoneLines = hs.zoneLines;
		auto nearZoneLine = [&](float x, float y) {
			for (size_t k = 0; k < zoneLines.size(); k++)
				if (fabsf(zoneLines[k].first - x) < 80 && fabsf(zoneLines[k].second - y) < 80)
					return true;
			return false;
		};
		std::string recovering;	// the corpse we are going back to
		long lastAssistCall = 0, lastMeleeMsg = 0, waitSince = 0;
		int castRefusals = 0;
		long expectExpBy = 0, lastPacket = NowMs(), silentSince = 0;	// a kill that should give experience; the zone's last word
		std::string expectExpFrom;
		int expectExpLevel = 0;
		bool sharedTarget = false;	// another player hit our target
		int hitsOurs = 0;	// the monster we go to because it is on one of our group
		bool helpPending = false;	// leader: asked the zone what a member in trouble fights
		unsigned moveTick = 0;
		long specialReady = 0, tauntReady = 0, onOtherAt = 0;	// kicks and taunts; when our target last hit another member
		int onOther = 0;
		int tooFar = 0, tooFarBefore = 0, cantSee = 0, restStartHp = 100;
		bool restUseless = false;
		bool closeIn = false, backOff = false;
		int target = 0;
		long start = NowMs(), lastTick = start, stateSince = start, lastStatus = start, lastHitTaken = 0, lastNoPrey = 0;
		const float speed = kRunSpeed;
		std::set<int> skip;				// prey we gave up on or must not attack
		std::map<int, int> faction;		// OP_Consider answers, by NPC id
		std::set<int> attackers;
		bool sitting = false;
		int lootedItems = 0, fightHits = 0;
		uint8_t lastHeading = 0, headingOffset = 0;
		long lastHitDealt = 0;
		auto setState = [&](State s, const char* why) {
			if (s == state) return;
			state = s;
			stateSince = NowMs();
			if (s == Rest) restStartHp = myHp;
			const char* tn = mobs.count(target) ? mobs[target].name.c_str() : myCorpses.count(target) ? myCorpses[target].name.c_str() : "-";
			BotLog(charname, st.zone, "action=%s target=%s(%d) hp=%d%% why=%s", names[s], tn, target, myHp, why);
		};
		long posSentAt = 0;
		auto sendPos = [&](float tx, float ty, bool walking) {
			posSentAt = NowMs();
			unsigned char u[15];
			memset(u, 0, sizeof(u));
			short y = (short)meY, x = (short)meX, zz = (short)(meZ * 10);
			u[0] = st.myId & 0xff; u[1] = st.myId >> 8;
			u[2] = walking ? kRunAnim : 0;
			// right on top of it, the direction means nothing: keep the last heading
			if ((tx - meX) * (tx - meX) + (ty - meY) * (ty - meY) > 0.25f)
				lastHeading = HeadingTowards(meX, meY, tx, ty);
			// standing: plus the turn we are trying, if the zone says we do not face the target
			u[3] = walking ? lastHeading : (uint8_t)(lastHeading + headingOffset);
			memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
			// The zone passes a player's update on only when its deltas change (else every 10 s): a
			// walking bot flips the lowest delta_y bit, which the zone divides away (delta / 125) before
			// other clients see it, so that every step reaches the others.
			if (walking)
				u[11] = (++moveTick & 1) ? 1 : 2;
			z.Send(kClientUpdate, u, sizeof(u));
		};
		auto sit = [&](bool down) {
			if (down == sitting) return;
			unsigned char sa[12];
			memset(sa, 0, sizeof(sa));
			sa[0] = st.myId & 0xff; sa[1] = st.myId >> 8; sa[4] = 14; sa[8] = down ? 110 : 100;
			z.Send((int16)0xf520, sa, sizeof(sa));
			sitting = down;
			BotLog(charname, st.zone, "action=%s hp=%d%%", down ? "Sit" : "Stand", myHp);
		};
		auto cast = [&](int gem, const BotSpell* sp, int on, const std::string& onName, const char* why) {
			if (gem < 0 || !sp || myMana < sp->mana || NowMs() < castReady)
				return false;
			const int spell = sp->id;
			unsigned char c[16];	// CastSpell_Struct: slot, spell, inventory slot (0xffff: a gem), target
			memset(c, 0, sizeof(c));
			c[0] = gem;
			c[2] = spell & 0xff; c[3] = spell >> 8;
			c[4] = 0xff; c[5] = 0xff;
			c[8] = on & 0xff; c[9] = on >> 8;
			sit(false);
			z.Send((int16)0x7e21, c, sizeof(c));	// OP_CastSpell
			castUntil = NowMs() + sp->castMs + 250;	// no moving meanwhile
			castReady = castUntil + sp->recoverMs;
			hs.casts++;
			BotLog(charname, st.zone, "action=Cast spell=%s target=%s hp=%d%% mana=%d why=%s", sp->name, onName.c_str(), myHp, myMana, why);
			return true;
		};
		auto castHeal = [&](const char* why) {
			return cast(healGem, heal, st.myId, charname, why);
		};
		// /gsay: the client sends one ChannelMessage per member, its name first, channel 2
		auto gsay = [&](const std::string& text) {
			std::set<std::string> to = members;
			if (!leaderName.empty() && leaderName != charname) to.insert(leaderName);
			for (std::set<std::string>::iterator it = to.begin(); it != to.end(); ++it)
			{
				std::vector<unsigned char> m(70 + text.size() + 1, 0);
				strncpy((char*)&m[0], it->c_str(), 31);
				strncpy((char*)&m[32], charname.c_str(), 31);
				m[66] = 2;
				memcpy(&m[70], text.c_str(), text.size());
				z.Send(kChannelMessage, &m[0], m.size());
			}
			if (!to.empty())
				BotLog(charname, st.zone, "action=GSay text=%s", text.c_str());
		};
		// chat (milestone 4): who we are for chatd, what we heard, the one request in flight
		ChatClient chat;
		std::vector<std::string> heard;
		auto personaJson = [&]() {
			char b[160];
			snprintf(b, sizeof(b), "{\"race\":\"%s\",\"class\":\"%s\",\"level\":%d}", RaceName(myRace), ClassName(myClass), myLevel);
			return std::string(b);
		};
		auto askLine = [&](const char* kind, const std::string& channel, const std::string& extraVars) {
			char b[400];
			snprintf(b, sizeof(b), "{\"bot\":\"%s\",\"kind\":\"%s\",\"channel\":\"%s\",\"vars\":{\"level\":%d,\"class\":\"%s\",\"zone\":\"%s\"%s}}",
			         charname.c_str(), kind, channel.c_str(), myLevel, ClassName(myClass), st.zone.c_str(), extraVars.c_str());
			return chat.Ask("/line", b, channel, "");
		};
		auto addressed = [&](const std::string& channel, const std::string& from, const std::string& text) {
			std::string h = "[";
			for (size_t k = 0; k < heard.size(); k++)
				h += (k ? "," : "") + std::string("\"") + JsonEscape(heard[k]) + "\"";
			h += "]";
			std::string body = "{\"bot\":\"" + JsonEscape(charname) + "\",\"persona\":" + personaJson() + ",\"zone\":\"" + st.zone
			                   + "\",\"channel\":\"" + channel + "\",\"from\":\"" + JsonEscape(from) + "\",\"text\":\"" + JsonEscape(text)
			                   + "\",\"heard\":" + h + "}";
			if (chat.Ask("/reply", body, channel, from))
				BotLog(charname, st.zone, "action=Addressed channel=%s from=%s", channel.c_str(), from.c_str());
		};
		askLine("hello", "", "");	// chatd learns our name: bots never get LLM answers from bots
		long lastLfg = 0;
		auto attack = [&](bool on) {
			uint32_t v = on ? 1 : 0;
			z.Send(kAutoAttack, &v, sizeof(v));
		};
		// walks toward a point, stops `stop` units short; true when there
		// Milestone 7: a try at a corpse that ended badly. The first time the bot comes back to it five
		// minutes later; the second time it gives the corpse up and asks for help on OOC. True when given up.
		auto corpseFailed = [&](const std::string& corpse, const char* why) {
			int n = ++hs.corpseFailures[corpse];
			float cx = 0, cy = 0;
			for (std::map<int, Mobile>::iterator it = myCorpses.begin(); it != myCorpses.end(); ++it)
				if (it->second.name == corpse) { cx = it->second.x; cy = it->second.y; }
			if (n < 2)
			{
				hs.corpseRetryAt[corpse] = NowMs() + 300000;
				BotLog(charname, st.zone, "action=CorpseRunFailed corpse=%s why=%s tries=%d retry_in=300", corpse.c_str(), why, n);
				return false;
			}
			BotLog(charname, st.zone, "action=AbandonCorpse corpse=%s why=%s tries=%d", corpse.c_str(), why, n);
			hs.emptiedCorpses.insert(corpse);
			hs.helpCorpse = corpse;
			hs.helpX = cx; hs.helpY = cy;
			return true;
		};
		long lastAvoid = 0;
		// NPCs we keep away from: 3 levels above us or more (1 for a named), neither a guard nor known to leave us
		// alone (Grobb's guards are Bashers: trolls ran from them). Unless it is on us.
		auto isDanger = [&](int id) {
			const Mobile& m = mobs[id];
			if (!m.alive || IsTownsfolkName(m.name) || !TooStrong(myLevel, m.level, !IsPreyName(m.name)))
				return false;
			return !faction.count(id) || AttacksFirst(faction[id]) || attackers.count(id) > 0;
		};
		// what a group has no chance against either: its members keep away too (they walked up to a level
		// 27 skeleton at level 5, came back from their bind point to the same place, and died again)
		auto isDeadly = [&](int id) { return mobs[id].level >= myLevel + 6 && isDanger(id); };
		// how many bots are at that mob; -1 when a real player is (their fight: we keep out of it)
		auto fightersOn = [&](int id) {
			int n = 0;
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
				if (it->first != st.myId && it->second.alive && fabsf(it->second.x - mobs[id].x) < 30 && fabsf(it->second.y - mobs[id].y) < 30)
				{
					if (!IsBotName(it->second.name)) return -1;
					n++;
				}
			return n;
		};
		// the closest bot that can deal with that mob, some way from us (a floor apart is a long way round); 0: nobody
		auto helperFor = [&](int id) {
			int who = 0;
			float least = 800;
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
			{
				const Mobile& p = it->second;
				float d = sqrtf((p.x - meX) * (p.x - meX) + (p.y - meY) * (p.y - meY)) + (fabsf(p.z - meZ) < 20 ? 0 : 4 * fabsf(p.z - meZ));
				if (it->first != st.myId && p.alive && p.hp >= 50 && IsBotName(p.name) && p.level >= mobs[id].level - 1 && d > 30 && d < least)
					{ least = d; who = it->first; }
			}
			return who;
		};
		// is one of us, in health, that close?
		auto botNear = [&](float reach) {
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
			{
				const Mobile& p = it->second;
				if (it->first != st.myId && p.alive && p.hp >= 50 && IsBotName(p.name) && fabsf(p.x - meX) < reach && fabsf(p.y - meY) < reach)
					return true;
			}
			return false;
		};
		// a bot close to that mob, in health, that would come and help against it
		auto matesNear = [&](int id) {
			int n = 0;
			for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
			{
				const Mobile& p = it->second;
				if (it->first != st.myId && p.alive && p.hp >= 80 && IsBotName(p.name) && TeamPrey(p.level, mobs[id].level) && mobs[id].level <= p.level + 1 &&
				    fabsf(p.x - mobs[id].x) < 150 && fabsf(p.y - mobs[id].y) < 150)
					n++;
			}
			return n;
		};
		std::map<int, long> considered;	// the strong ones, and when we asked
		auto consider = [&](int id) {
			unsigned char c[28];	// Consider_Struct: the zone drops any other size
			memset(c, 0, sizeof(c));
			c[0] = st.myId & 0xff; c[1] = st.myId >> 8;
			c[4] = id & 0xff; c[5] = id >> 8;
			z.Send((int16)0x3721, c, sizeof(c));
		};
		float keepAway = kKeepAway, passBy = kPassBy;	// (less in a dungeon, below: its walls keep apart, and its mobs stand close)
		BotMap map;
		LoadZoneMap(map, st.zone);
		// on another floor of a dungeon, with the ground between: it does not notice who stands there. A group turned about for
		// half an hour on the upper floor of Blackburrow, away from a named under its feet
		auto otherFloor = [&](const Mobile& m, float x, float y, float z) {
			return map.Covered() && fabsf(m.z - z) > 20 && map.Blocked(m.x, m.y, m.z + 3, x, y, z + 3);
		};
		auto nearDanger = [&](float x, float y, float z, float range) {
			for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
				if (fabsf(it->second.x - x) < range && fabsf(it->second.y - y) < range && isDanger(it->first) && !otherFloor(it->second, x, y, z))
					return true;
			return false;
		};
		// a danger that the walk to that place passes by (0: none)
		auto dangerOnTheWay = [&](float x, float y) {
			for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
				if (DistToWalk(it->second.x, it->second.y, meX, meY, x, y) < passBy && isDanger(it->first))
					return it->first;
			return 0;
		};
		{
			// round the zone lines, not through them: back from town, the shortest way led into the tunnel again
			std::vector<ZoneLine> known = LoadZoneLines(getenv("EQBOT_ZONELINES") ? getenv("EQBOT_ZONELINES") : "../botd/paths/zonelines.tsv");
			for (size_t i = 0; i < known.size(); i++)
				if (known[i].zone == st.zone && known[i].mode == 0)
					map.lines.push_back(BotMap::Line{ known[i].x, known[i].y, known[i].range + 3 });
		}
		const float zAbove = ZAbove(myRace);
		// a fight lost against something we thought fit to hunt: weaker prey next (a level 6 shaman without
		// armor beats the swamp's level 5s, and loses to Befallen's)
		auto lostTo = [&](int id) {
			if (!mobs.count(id) || isDanger(id) || hs.caution >= 5)
				return;
			hs.caution++;
			hs.easyKills = 0;
			BotLog(charname, st.zone, "action=Caution levels=%d why=lost_to_%s level=%d", hs.caution, mobs[id].name.c_str(), mobs[id].level);
		};
		BotWalker walker;
		walker.paths = !getenv("EQBOT_NOPATH");
		walker.solid = map.Covered();	// a dungeon's walls are walls; an open zone's map has holes and odd corners
		if (walker.solid) { keepAway = 60; passBy = 0; }
		bool noWay = false;	// walkTo's last word: no path leads there
		long purse = 0;	// what we came in with, in copper (platinum, gold, silver, copper at 2460)
		if (pp.size() >= 2476)
		{
			uint32_t coins[4];
			memcpy(coins, &pp[2460], sizeof(coins));
			purse = coins[0] * 1000L + coins[1] * 100L + coins[2] * 10L + coins[3];
		}
		int healsOn = 0, healedAt = -1;	// the fight we heal in, and our health when we last did
		int approachId = 0;	// the prey we walk to, and the time that walk may take
		long approachMs = 60000;
		long lastThrough = 0;
		std::set<int> fledFrom;	// the ones too strong for us we ran from already
		std::set<int> ranFrom;	// the ones we left to those who fought them with us
		std::set<int> beatenBy;	// the ones we lost to in this life and could not shake off: counted once, and no second flight
		BotLog(charname, st.zone, "action=Map loaded=%d", map.Loaded() ? 1 : 0);
		// a bot that touched a zone line and did not follow keeps the other zone's coordinates in its profile:
		// it came back in the rock, far outside the dungeon
		if (walker.solid && map.Ground(meX, meY, meZ + 8) == BotMap::kNoGround && map.Ground(campX, campY, campZ + 8) != BotMap::kNoGround)
		{
			BotLog(charname, st.zone, "action=BackToCamp from=%.0f,%.0f,%.0f", meX, meY, meZ);
			meX = campX; meY = campY; meZ = campZ;
		}
		// The last place where it stood on something. The way to a gnoll at the top of the hollow trunk of Blackburrow left the
		// leader of a group hanging in the trunk, nothing within 30 units below: no way out of there, and the group waited
		// around it for an hour.
		auto hanging = [&]() { return walker.solid && map.Ground(meX, meY, meZ) < meZ - zAbove - 10; };
		float firmX = campX, firmY = campY, firmZ = campZ;
		auto walkTo = [&](float tx, float ty, float tz, float step, float stop) {
			float dx = tx - meX, dy = ty - meY, dist = sqrtf(dx * dx + dy * dy);
			noWay = false;
			if (dist <= stop + 1)
			{
				// right above or under it, a floor apart, is not there
				noWay = walker.solid && fabsf(tz - meZ) > 20;
				sendPos(tx, ty, false); walker.Reset();
				return !noWay;
			}
			if (NowMs() < castUntil) return false;	// moving breaks a cast
			float s = std::min(step, dist - stop);
			if (map.Loaded())
			{
				// where we stand: the surface under us (our z may be a target's, or one from before the map)
				float feet = map.Feet(meX, meY, meZ, zAbove), fromX = meX, fromY = meY, fromZ = meZ;
				if (!hanging()) { firmX = meX; firmY = meY; firmZ = meZ; }
				BotWalker::Step r = walker.Walk(map, meX, meY, feet, tx, ty, s, NowMs(), walker.solid && tz != meZ ? tz : BotMap::kNoGround);
				noWay = r.stuck;
				if (r.stuck && hanging())
				{
					BotLog(charname, st.zone, "action=BackOnGround from=%.0f,%.0f,%.0f to=%.0f,%.0f,%.0f", meX, meY, meZ, firmX, firmY, firmZ);
					meX = firmX; meY = firmY; meZ = firmZ;
					walker.Reset();
					sendPos(tx, ty, false);
					return false;
				}
				if (r.newDetour)
					BotLog(charname, st.zone, "action=Detour turn=%d pos=%.0f,%.0f,%.0f", r.turn, fromX, fromY, fromZ);
				if (r.search)
					BotLog(charname, st.zone, "action=%s from=%.0f,%.0f to=%.0f,%.0f points=%d ms=%ld", r.search > 0 ? "Path" : "NoPath", fromX, fromY, tx, ty, r.points, r.ms);
				if (r.through)
				{
					if (NowMs() - lastThrough > 5000)
					{
						BotLog(charname, st.zone, "action=ThroughWall pos=%.0f,%.0f,%.0f to=%.0f,%.0f", fromX, fromY, fromZ, tx, ty);
						lastThrough = NowMs();
					}
					hs.throughWall++;
					meZ = tz;
					sendPos(tx, ty, true);
				}
				else if (r.moved)
				{
					meZ = feet + zAbove;
					sendPos(r.headX, r.headY, true);
				}
				return false;
			}
			meX += dx / dist * s; meY += dy / dist * s; meZ = tz;	// no map: straight at the target's height
			sendPos(tx, ty, true);
			return false;
		};
		auto invite = [&](int id, const std::string& n) {
			lastInvite[n] = NowMs();
			uint16_t t[2] = { (uint16_t)id, 0 };	// the zone sends the invite to our target
			z.Send(kClientTarget, t, sizeof(t));
			unsigned char gi[91];	// GroupInvite: invited[30], inviter[30], unknown[31]
			memset(gi, 0, sizeof(gi));
			strncpy((char*)gi, n.c_str(), 29);
			strncpy((char*)gi + 30, charname.c_str(), 29);
			z.Send((int16)0x4020, gi, sizeof(gi));
			BotLog(charname, st.zone, "action=Invite name=%s", n.c_str());
		};
		auto holdsOf = [&](const Mobile& c) { return hs.corpseItems.count(c.name) ? hs.corpseItems[c.name] : 8; };	// (8: from an earlier session, unknown)
		auto worthIt = [&](const Mobile& c) {
			return !hs.emptiedCorpses.count(c.name) && CorpseWorth(holdsOf(c), sqrtf((c.x - meX) * (c.x - meX) + (c.y - meY) * (c.y - meY)), worn.size() >= 7 && worn.count(13));
		};
		// someone is on us: fight back, whatever we were doing (but running away)
		auto attackedBy = [&](int from) {
			// naked, a few seconds from our corpse: no blow would help, our equipment will. Already taking it back: three
			// seconds, and it is done (a bot turned to fight with the corpse still open, and died there five times)
			if (state == Recover && myCorpses.count(target) &&
			    (!myCorpses[target].alive || (worn.size() < 7 && fabsf(myCorpses[target].x - meX) < 400 && fabsf(myCorpses[target].y - meY) < 400)))
				return;
			// (resting, what we ran from is still our target: it caught up)
			if ((from != target || state == Rest) && state != Fight && state != Flee && state != Dead)
			{
				if (attackers.insert(from).second)
				{
					BotLog(charname, st.zone, "action=Attacked by=%s(%d) hp=%d%%", mobs[from].name.c_str(), from, myHp);
					if (member && grouped)
						gsay("help");
				}
				sit(false);
				target = from;
				state = Seek;	// so that the change is logged
				// one flight from each: it runs as fast as we do, and who only ever runs dies without a blow
				if ((member ? isDeadly(from) : isDanger(from)) && fledFrom.insert(from).second)
				{
					// a named far above us: no fight to win, run to the camp (its guards), or
					// straight away from it when we are already there
					fleeX = campX; fleeY = campY;
					if (fabsf(meX - campX) + fabsf(meY - campY) < 40)
					{
						float dx = meX - mobs[from].x, dy = meY - mobs[from].y, d = sqrtf(dx * dx + dy * dy) + 0.01f;
						fleeX = meX + dx / d * 150; fleeY = meY + dy / d * 150;
					}
					if (nearZoneLine(fleeX, fleeY)) { fleeX = campX; fleeY = campY; }
					attack(false);
					fleeTo = 0;
					setState(Flee, "attacked by a named");
				}
				// back from a death without its equipment: to the others, who finish what follows it. (A level 7 gnoll at the
				// entrance of Blackburrow killed two of level 8 seven times in ten minutes, bare hands, their group 150 units away)
				else if (joins && !Equipped(myLevel, worn.size(), worn.count(13) > 0) && (fleeTo = helperFor(from)) != 0 && fledFrom.insert(from).second)
				{
					attack(false);
					setState(Flee, "to the others, without equipment");
				}
				// one that heals itself, and nobody of us near: lost alone (SoloMax), won with them
				else if (joins && myLevel >= 11 && Heals(mobs[from].cls) && mobs[from].level > SoloMax(myLevel, true, true) && !botNear(150) &&
				         (fleeTo = helperFor(from)) != 0 && fledFrom.insert(from).second)
				{
					attack(false);
					setState(Flee, "to the others, it heals itself");
				}
				else
					setState(Approach, "attacked");
			}
		};

		std::map<std::pair<int, int>, int> floodCount;	// (opcode, spawn) -> packets this second
		long floodSince = NowMs(), lastFlood = 0;
		while (NowMs() < deadline && state != Dead && !g_leave)
		{
			long tickEnd = NowMs() + 250;
			while (NowMs() < tickEnd)
			{
				std::vector<Packet*> got = z.Poll((int)(tickEnd - NowMs()));
				if (!got.empty()) lastPacket = NowMs();
				// a flood: the zone tells the same thing hundreds of times a second (whom about: the packet's
				// first spawn id, wherever it is one we know)
				for (size_t i = 0; i < got.size(); i++)
				{
					const unsigned char* b = got[i]->pBuffer;
					if (got[i]->opcode == kMobUpdate)	// a count, then who moved: 15 bytes each
					{
						for (size_t o = 4; o + 15 <= got[i]->size; o += 15)
							floodCount[std::make_pair((int)got[i]->opcode, b[o] | (b[o + 1] << 8))]++;
						continue;
					}
					int about = 0;
					for (size_t o = 0; o + 2 <= got[i]->size && o <= 4 && !about; o += 2)
						if (mobs.count(b[o] | (b[o + 1] << 8)) || players.count(b[o] | (b[o + 1] << 8)))
							about = b[o] | (b[o + 1] << 8);
					floodCount[std::make_pair((int)got[i]->opcode, about)]++;
				}
				if (NowMs() - floodSince >= 1000)
				{
					std::pair<int, int> top(0, 0);
					int most = 0, all = 0;
					for (std::map<std::pair<int, int>, int>::iterator it = floodCount.begin(); it != floodCount.end(); ++it)
					{
						all += it->second;
						if (it->second > most) { most = it->second; top = it->first; }
					}
					if (most >= 100 && NowMs() - lastFlood > 5000)
					{
						Anomaly(charname, st.zone, "packet_flood", "opcode=0x%04x per_s=%d of=%d target=%s(%d) level=%d", top.first, most, all,
						        mobs.count(top.second) ? mobs[top.second].name.c_str() : players.count(top.second) ? players[top.second].name.c_str() : "-",
						        top.second, mobs.count(top.second) ? mobs[top.second].level : 0);
						lastFlood = NowMs();
					}
					floodCount.clear();
					floodSince = NowMs();
				}
				for (size_t i = 0; i < got.size(); i++)
				{
					const Packet* p = got[i];
					const unsigned char* b = p->pBuffer;
					if (p->opcode == kMobUpdate && p->size >= 4)
					{
						int n = b[0] | (b[1] << 8);
						for (int k = 0; k < n && 4 + (k + 1) * 15 <= (int)p->size; k++)
						{
							const unsigned char* m = b + 4 + k * 15;
							int id = m[0] | (m[1] << 8);
							Mobile* o = mobs.count(id) ? &mobs[id] : players.count(id) ? &players[id] : 0;
							if (!o) continue;
							o->y = (short)(m[5] | (m[6] << 8));
							o->x = (short)(m[7] | (m[8] << 8));
							o->z = (short)(m[9] | (m[10] << 8)) / 10.0f;
							o->anim = (signed char)m[2]; o->heading = m[3]; o->seen = NowMs(); o->lost = false;
						}
					}
					else if ((p->opcode == kNewSpawn && p->size >= 168) || p->opcode == kZoneSpawns)
					{
						// one NPC, or a batch of them (a zone that just booted fills up after we are in)
						std::vector<SpawnInfo> fresh;
						if (p->opcode == kZoneSpawns)
							fresh = DecodeSpawns(std::vector<std::vector<unsigned char> >(1, std::vector<unsigned char>(b, b + p->size)));
						else
						{
							std::vector<unsigned char> d(b, b + p->size);
							Decrypt(d, 0, 0x65e7, 9, 13, false);
							fresh.push_back(ParseSpawn(&d[4]));
						}
						for (size_t k = 0; k < fresh.size(); k++)
						{
							const SpawnInfo& si = fresh[k];
							CheckSpawn(charname, st.zone, si);
							if (si.npc != 1)
							{
								addPlayer(si);
								continue;
							}
							mobs[si.id] = Mobile{ si.name, si.level, si.x, si.y, si.z, 100, true };
							mobs[si.id].cls = si.cls;
							players.erase(si.id);
							skip.erase(si.id);
							faction.erase(si.id);
							attackers.erase(si.id);	// the zone gives a dead one's id to the next spawn
							fledFrom.erase(si.id);
							beatenBy.erase(si.id); ranFrom.erase(si.id);
						}
					}
					else if (p->opcode == (int16)0xb220 && p->size >= 12)	// SpawnHPUpdate: id, cur, max
					{
						int id = b[0] | (b[1] << 8);
						int cur = b[4] | (b[5] << 8) | (b[6] << 16) | (b[7] << 24);
						int max = b[8] | (b[9] << 8) | (b[10] << 16) | (b[11] << 24);
						if (id == st.myId && max > 0) { myHp = cur * 100 / max; myMaxHp = max; knockedOut = cur <= 0; }
						else if (mobs.count(id)) mobs[id].hp = max > 0 ? cur * 100 / max : cur;
						else if (players.count(id)) players[id].hp = max > 0 ? cur * 100 / max : cur;
					}
					else if (p->opcode == (int16)0x5721 && p->size >= 4)	// Stamina: food, water (6000 full, 0 famished)
					{
						int foodLevel = (short)(b[0] | (b[1] << 8)), waterLevel = (short)(b[2] | (b[3] << 8));
						if (pendingType && NowMs() - lastConsume > 3000)
						{
							// the zone refused it (nothing consumable in that slot): forget the slot
							std::map<int, int>& stock = pendingType == 1 ? food : drink;
							if ((pendingType == 1 ? foodLevel : waterLevel) <= pendingLevel && stock.erase(pendingSlot))
								BotLog(charname, st.zone, "action=ConsumeFailed what=%s slot=%d", pendingType == 1 ? "food" : "drink", pendingSlot);
							pendingType = 0;
						}
						if (NowMs() - lastConsume > 3000)
						{
							if (foodLevel < 2000) consume(food, 1, "food", foodLevel);
							else if (waterLevel < 2000) consume(drink, 2, "drink", waterLevel);
						}
					}
					else if (p->opcode == (int16)0x7f21 && p->size >= 2)	// ManaChange: new mana, spell
					{
						int m = b[0] | (b[1] << 8);
						if (m > myMana) lastManaRise = NowMs();
						myMana = m;
						maxMana = std::max(maxMana, m);
					}
					else if (p->opcode == kSpecialMesg && p->size > 4 && castReady > NowMs()
					         && (std::string((const char*)b + 4, strnlen((const char*)b + 4, p->size - 4)).find("out of range") != std::string::npos
					             || std::string((const char*)b + 4, strnlen((const char*)b + 4, p->size - 4)).find("Insufficient mana") != std::string::npos))
					{
						// the zone refused our spell: wait before trying again (a healer kept recasting)
						bool range = std::string((const char*)b + 4, strnlen((const char*)b + 4, p->size - 4)).find("range") != std::string::npos;
						castUntil = NowMs(); castReady = castUntil + 8000;
						BotLog(charname, st.zone, "action=CastRefused why=%s", range ? "out_of_range" : "mana");
						if (++castRefusals >= 5)
							Anomaly(charname, st.zone, "cast_refused", "why=%s in_a_row=%d", range ? "out_of_range" : "mana", castRefusals);
					}
					else if (p->opcode == kSpecialMesg && p->size > 4 && state == Loot
					         && std::string((const char*)b + 4, strnlen((const char*)b + 4, p->size - 4)).find("no room for this item") != std::string::npos)
					{
						// the packs are full and the cursor taken: what we loot stays on the corpses. Off to
						// sell (EQBOT_TOWN), at most once in 20 minutes; at the group's camp, only once it is over: the
						// coins still come, and the others would be left there without us
						if (!packsFull)
							BotLog(charname, st.zone, "action=PacksFull town=%d", getenv("EQBOT_TOWN") ? 1 : 0);
						packsFull = true;
						if (getenv("EQBOT_TOWN") && !atParty && (!hs.lastTown || NowMs() - hs.lastTown > 1200000))
							hs.wantTown = true;
					}
					else if (p->opcode == kSpecialMesg && p->size > 4 && (state == Fight || state == Approach))
					{
						// why an auto-attack swing did not go: get closer, or face the target again
						std::string text((const char*)b + 4, strnlen((const char*)b + 4, p->size - 4));
						bool far = text.find("too far away") != std::string::npos, blind = text.find("can't see your target") != std::string::npos;
						if (far) { tooFar++; closeIn = true; }
						if (blind) { cantSee++; backOff = true; }
						if ((far || blind) && NowMs() - lastMeleeMsg > 10000)
						{
							const Mobile* t = mobs.count(target) ? &mobs[target] : 0;
							BotLog(charname, st.zone, "action=MeleeBlocked why=%s too_far=%d cant_see=%d target=%s(%d) target_hp=%d%% dist=%.1f target_anim=%d target_heading=%d seen_ms_ago=%ld my_heading=%d",
							       far ? "too_far" : "cant_see", tooFar, cantSee, t ? t->name.c_str() : "-", target, t ? t->hp : 0,
							       t ? sqrtf((t->x - meX) * (t->x - meX) + (t->y - meY) * (t->y - meY)) : 0.0f, t ? t->anim : 0, t ? t->heading : 0,
							       t && t->seen ? NowMs() - t->seen : -1L, (int)(uint8_t)(lastHeading + headingOffset));
							lastMeleeMsg = NowMs();
						}
					}
					else if (p->opcode == (int16)0x4d21 && p->size >= 44)	// TeleportPC: zone[16], ..., y, x, z at 32
					{
						std::string to((const char*)b, strnlen((const char*)b, 16));
						float ty, tx, tz;
						memcpy(&ty, b + 32, 4); memcpy(&tx, b + 36, 4); memcpy(&tz, b + 40, 4);
						if (to == st.zone)
						{
							// moved within the zone (a GM summon, a teleport pad)
							meX = tx; meY = ty; meZ = tz;
							BotLog(charname, st.zone, "action=Teleported pos=%.0f,%.0f,%.0f", meX, meY, meZ);
						}
						else if (zoneLines.empty() || fabsf(zoneLines.back().first - meX) + fabsf(zoneLines.back().second - meY) > 20)
						{
							// a zone line: bots do not change zones yet, so step back and keep away from it
							// (the zone would send this at every update spent in the line)
							zoneLines.push_back(std::make_pair(meX, meY));
							BotLog(charname, st.zone, "action=ZoneLine to=%s at=%.0f,%.0f", to.c_str(), meX, meY);
							Anomaly(charname, st.zone, "zone_line", "to=%s at=%.0f,%.0f", to.c_str(), meX, meY);
							float dx = campX - meX, dy = campY - meY, d = sqrtf(dx * dx + dy * dy) + 0.01f;
							// (never past the camp, and in a dungeon not into the wall: then less far, or the camp itself)
							float back = std::min(40.0f, d), bz;
							while (walker.solid && back > 5 && !map.Walkable(meX, meY, map.Feet(meX, meY, meZ, zAbove), meX + dx / d * back, meY + dy / d * back,
							       BotWalker::kStepUp, BotWalker::kEye, bz))
								back -= 5;
							if (walker.solid && back <= 5)
							{
								meX = campX; meY = campY; meZ = campZ;
							}
							else
							{
								meX += dx / d * back;
								meY += dy / d * back;
							}
							sendPos(campX, campY, false);
							if (state == Approach || state == Recover) { skip.insert(target); state = Seek; }
						}
					}
					else if (p->opcode == (int16)0x2b20 && p->size >= 2 && players.count(b[0] | (b[1] << 8)))	// DeleteSpawn: a player left
						players.erase(b[0] | (b[1] << 8));
					else if (p->opcode == (int16)0x4020 && p->size >= 60)	// GroupInvite: invited[30], inviter[30]
					{
						std::string invited((const char*)b, strnlen((const char*)b, 30)), inviter((const char*)b + 30, strnlen((const char*)b + 30, 30));
						// join, or join again our leader (after a death, or a group refresh we misread)
						bool wanted = !joins || !IsBotName(inviter) || (party > 1 && !hs.wantTown);
						if (invited == charname && !wanted)
							;	// a bot of a camp for groups on its way through ours, or we are about to go to town
						else if (invited == charname && (((joins ? members.empty() : invitees.empty()) && (!grouped || inviter == leaderName)) ||
						         (joins && grouped && leaderName == charname && state != Fight && IsBotName(inviter) && PairJoins((int)members.size() + 1, party, charname, inviter))))
						{
							if (!members.empty())	// (the zone takes us out of our pair first)
							{
								BotLog(charname, st.zone, "action=Merge with=%s left=%s", inviter.c_str(), members.begin()->c_str());
								mergedAt = NowMs();
								members.clear(); medding.clear(); strayAt.clear();
							}
							unsigned char gf[60];	// GroupFollow: leader[30], invited[30]
							memset(gf, 0, sizeof(gf));
							strncpy((char*)gf, inviter.c_str(), 29);
							strncpy((char*)gf + 30, charname.c_str(), 29);
							z.Send((int16)0x4220, gf, sizeof(gf));
							grouped = true;
							following = true;
							leaderName = inviter;
							leaderLostAt = 0;
							if (joins) member = true;
							if (joins && state == Fight) gsay("help");	// in the middle of a fight of our own
							BotLog(charname, st.zone, "action=Join leader=%s", inviter.c_str());
						}
					}
					else if (p->opcode == (int16)0x4220 && p->size >= 60)	// GroupFollow relayed to the leader
					{
						std::string joined((const char*)b + 30, strnlen((const char*)b + 30, 30));
						if (joined != charname && (members.insert(joined).second || leaderName != charname))
						{
							grouped = true;	// (the zone may have told us of the member first)
							leaderNext = false;
							leaderName = charname;
							invited.erase(joined);
							BotLog(charname, st.zone, "action=Joined member=%s size=%d", joined.c_str(), (int)members.size() + 1);
						}
					}
					else if (p->opcode == (int16)0x2640 && p->size >= 225)	// GroupUpdate: receiver[32], sender[32], ..., action at 224
					{
						std::string who((const char*)b + 32, strnlen((const char*)b + 32, 32));
						int action = b[224];
						if (action == 0)
						{
							// the zone refreshes a group as "you leave" then every member again, the leader first: another
							// one when ours left the game (a bot followed the old one, back alone, for an hour)
							if (leaderNext && who != charname && !leaderName.empty() && who != leaderName)
							{
								leaderName = who;
								BotLog(charname, st.zone, "action=NewLeader leader=%s", who.c_str());
							}
							if (who != charname) leaderNext = false;
							if (!leaderName.empty()) grouped = true;
							if (who != charname && members.insert(who).second)
								BotLog(charname, st.zone, "action=GroupMember name=%s", who.c_str());
						}
						else if (action == 3 && members.erase(who))
							BotLog(charname, st.zone, "action=GroupLeft name=%s", who.c_str());
						else if (action == 4)
						{
							BotLog(charname, st.zone, "action=GroupLeft name=%s", charname.c_str());
							grouped = false;	// the leader stays known: its next invite is taken
							leaderNext = true;
							members.clear();
						}
					}
					else if (p->opcode == (int16)0x9721)	// GroupDelete: the leader disbanded
					{
						BotLog(charname, st.zone, "action=GroupDisbanded");
						members.clear();
						if (NowMs() - mergedAt > 5000)	// (else the pair we left: the group we joined comes right after)
						{
							grouped = false;
							leaderName.clear();
						}
					}
					else if (p->opcode == kChannelMessage && p->size > 70 && b[66] != 2)	// tell, say, ooc, shout...
					{
						int chan = b[66];
						std::string from((const char*)b + 32, strnlen((const char*)b + 32, 32));
						std::string text((const char*)b + 70, strnlen((const char*)b + 70, p->size - 70));
						if (from != charname && !from.empty())
						{
							heard.push_back(from + ": " + text);
							if (heard.size() > 5) heard.erase(heard.begin());
							std::string low = text, me = charname;
							for (size_t k = 0; k < low.size(); k++) low[k] = tolower(low[k]);
							for (size_t k = 0; k < me.size(); k++) me[k] = tolower(me[k]);
							if (chan == 7)
								addressed("tell", from, text);
							else if (chan == 8 && low.find(me) != std::string::npos)
								addressed("say", from, text);
						}
					}
					else if (p->opcode == kChannelMessage && p->size > 70 && b[66] == 2)	// group say
					{
						std::string from((const char*)b + 32, strnlen((const char*)b + 32, 32));
						std::string text((const char*)b + 70, strnlen((const char*)b + 70, p->size - 70));
						BotLog(charname, st.zone, "action=Heard from=%s text=%s", from.c_str(), text.c_str());
						heard.push_back(from + ": " + text);
						if (heard.size() > 5) heard.erase(heard.begin());
						static const char* words[] = { "assist", "sit", "follow", "camp", "help", "ready" };
						bool command = text.compare(0, 3, "oom") == 0;
						for (size_t k = 0; k < sizeof(words) / sizeof(words[0]); k++)
							command = command || text == words[k];
						if (!command && from != charname)
							addressed("group", from, text);	// chatd answers players only, never bots
						if (text == "help" && !member && members.count(from) && state != Fight && state != Loot && state != Dead)
						{
							// a member is attacked: /assist it, and go for what it fights
							int mid = playerByName(from);
							if (mid)
							{
								uint16_t a[2] = { (uint16_t)mid, 0 };
								z.Send((int16)0x0022, a, sizeof(a));
								helpPending = true;
							}
						}
						else if (text.compare(0, 3, "oom") == 0) medding.insert(from);
						else if (text == "ready") medding.erase(from);
						else if (from == leaderName && member)
						{
							int lid = playerByName(leaderName);
							if (text == "assist" && lid && !cleric)	// (a cleric only heals; a shaman does both)
							{
								uint16_t a[2] = { (uint16_t)lid, 0 };	// /assist: the zone answers with the leader's target
								z.Send((int16)0x0022, a, sizeof(a));
							}
							else if (text == "sit" && (state == Seek || state == Rest))
								setState(Rest, "leader rests");
							else if (text == "follow")
							{
								following = true;
								if (state == Rest && (!myMaxHp || myHp >= 70) && !medding.count(charname))
									setState(Seek, "leader moves on");
							}
							else if (text == "camp") following = false;
						}
					}
					else if (p->opcode == (int16)0x0022 && p->size >= 2 && (member || helpPending))	// /assist answer: their target
					{
						int id = b[0] | (b[1] << 8);
						bool help = !member;
						helpPending = false;
						if (id && mobs.count(id) && mobs[id].alive && id != target && state != Dead && state != Recover && state != Loot)
						{
							if (!help) hs.assists++;
							sit(false);
							target = id;
							state = Seek;
							if (help) hitsOurs = target;
							setState(Approach, help ? "help" : "assist");
						}
					}
					else if (p->opcode == (int16)0x3721 && p->size >= 12)	// Consider_Struct: player, target, faction
					{
						int id = b[4] | (b[5] << 8);
						int f = (int)(b[8] | (b[9] << 8) | (b[10] << 16) | ((unsigned)b[11] << 24));
						if (!faction.count(id) && considered.count(id) && mobs.count(id))
							BotLog(charname, st.zone, "action=Strong target=%s(%d) level=%d faction=%d attacks_first=%d", mobs[id].name.c_str(), id, mobs[id].level, f, AttacksFirst(f) ? 1 : 0);
						faction[id] = f;
					}
					else if (p->opcode == (int16)0x9821 && p->size >= 1)	// LevelUpdate: the new level, then whether it may be lower
					{
						int to = b[0];
						if (to >= 1 && to <= 100 && to != myLevel)
						{
							BotLog(charname, st.zone, "action=Level level=%d from=%d", to, myLevel);
							myLevel = to;
							prepareGems();	// (a spell of the new level may be in the book)
						}
					}
					else if (p->opcode == (int16)0x9921 && p->size >= 4)	// ExpUpdate: uint32 exp
					{
						long e = (long)(b[0] | (b[1] << 8) | (b[2] << 16) | ((unsigned long)b[3] << 24));
						expectExpBy = 0;
						if (myExp >= 0 && e != myExp)
						{
							hs.expGained += e - myExp;
							BotLog(charname, st.zone, "action=Exp exp=%ld gained=%ld", e, e - myExp);
						}
						myExp = e;
					}
					else if (p->opcode == (int16)0x5220 && p->size >= 136 && (state == Loot || state == Recover))	// ItemOnCorpse: equipSlot = loot slot
					{
						uint32_t corpse = target;
						int slot = (short)(b[134] | (b[135] << 8));
						unsigned char li[16];
						memset(li, 0, sizeof(li));
						memcpy(li, &corpse, 4);
						li[4] = st.myId & 0xff; li[5] = st.myId >> 8;
						li[8] = slot & 0xff; li[9] = slot >> 8;
						li[12] = 1;	// into the packs
						z.Send((int16)0xa020, li, sizeof(li));	// OP_LootItem
						BotLog(charname, st.zone, "action=LootItem corpse=%u item=%d slot=%d", corpse, b[130] | (b[131] << 8), slot);
						lootedItems++;
						carried++;
					}
					else if (p->opcode == (int16)0x3120 && p->size >= 214 && (state == Loot || state == Recover))	// OP_ItemTradeIn: where the zone put what we looted
					{
						// something we can wear and have nothing of: on at once, as a player would
						int from = (short)(b[134] | (b[135] << 8));
						if (from == 13 && !FitsSlot(b, p->size, 13) && !worn.count(14) && FitsSlot(b, p->size, 14))
						{
							// (a Fire Beetle Eye in the empty main hand: the zone would not swing for us any more)
							MoveItem(z, 13, 14);
							worn.insert(14);
							NoteGear(gear, 14, b);
							ShowWorn(z, st.myId, 14, b);
							BotLog(charname, st.zone, "action=Unequip item=%d from=13 to=14 why=no weapon", b[130] | (b[131] << 8));
						}
						else if (from >= 1 && from <= 21)	// the zone put it on by itself
						{
							worn.insert(from);
							NoteGear(gear, from, b);
						}
						else if (state == Loot && from >= 22 && from <= 29 && CanWear(b, p->size, myClass, myRace))
							for (size_t k = 0; k < sizeof(kWearOrder) / sizeof(kWearOrder[0]); k++)
							{
								int to = kWearOrder[k];
								if (!FitsSlot(b, p->size, to) || worn.count(to))
									continue;
								Wear(z, from, to);
								worn.insert(to);
								NoteGear(gear, to, b);
								ShowWorn(z, st.myId, to, b);
								hs.equipped++;
								BotLog(charname, st.zone, "action=Equip item=%d from=%d to=%d", b[130] | (b[131] << 8), from, to);
								break;
							}
					}
					else if (p->opcode == (int16)0xb520 && p->size >= 8 && (b[0] | (b[1] << 8)) == st.myId)	// OP_InspectRequest: a player looks at us
					{
						AnswerInspect(z, b[4] | (b[5] << 8), st.myId, gear);
						BotLog(charname, st.zone, "action=Inspected by=%d items=%d", b[4] | (b[5] << 8), (int)gear.size());
					}
					else if (p->opcode == kAction && p->size >= 16)
					{
						int to = b[0] | (b[1] << 8), from = b[4] | (b[5] << 8);
						int dmg = b[12] | (b[13] << 8) | (b[14] << 16) | (b[15] << 24);
						if (from == st.myId && to == target && dmg > 0) { hs.hitsDealt++; hs.damageDealt += dmg; fightHits++; lastHitDealt = NowMs(); headingOffset = 0; }
						if (from != st.myId && players.count(from) && mobs.count(to))
							mobs[to].touched = true;
						if (from == target && to != st.myId && players.count(to) && (members.count(players[to].name) || players[to].name == leaderName)) { onOther = from; onOtherAt = NowMs(); }
						else if (from == target && to == st.myId) onOther = 0;
						// our leader fights, or is attacked: a player does not always say "assist"
						if (member && joins && (state == Seek || state == Rest) && !medding.count(charname))
						{
							int lid = playerByName(leaderName), foe = lid && from == lid ? to : lid && to == lid ? from : 0;
							if (foe && mobs.count(foe) && mobs[foe].alive && fabsf(mobs[foe].x - meX) < 200 && fabsf(mobs[foe].y - meY) < 200)
							{
								hs.assists++;
								sit(false);
								target = foe;
								state = Seek;	// so that the change is logged
								setState(Approach, "leader fights");
							}
						}
						// one of ours is hit and calls only once, with no target yet for us to /assist: a wizard fought a gnoll for
						// forty minutes with its last mana, healed all along, two steps from the others who waited for it to be well
						if (joins && (state == Seek || state == Rest) && dmg > 0 && mobs.count(from) && mobs[from].alive && players.count(to) && to != st.myId &&
						    (members.count(players[to].name) || players[to].name == leaderName) && !medding.count(charname) &&
						    fabsf(mobs[from].x - meX) < 200 && fabsf(mobs[from].y - meY) < 200 && !isDeadly(from))
						{
							if (member) hs.assists++;
							sit(false);
							target = hitsOurs = from;
							state = Seek;
							setState(Approach, "one of ours is hit");
						}
						if (to == target && from != st.myId && players.count(from))
							sharedTarget = true;	// another player hit it: the experience may go to them
						if (to == st.myId && from && from != st.myId && !mobs.count(from) && !players.count(from))
						{
							Anomaly(charname, st.zone, "unknown_attacker", "id=%d damage=%d", from, dmg);
							mobs[from] = Mobile{ "unknown", myLevel, meX, meY, meZ, 100, true };	// next to us: fight back
						}
						if (to == st.myId && from != st.myId && mobs.count(from))
						{
							hs.hitsTaken++;
							lastHitTaken = NowMs();
							if (dmg > 0) hs.damageTaken += dmg;
							attackedBy(from);
						}
					}
					else if (p->opcode == (int16)0x4620 && p->size >= 34)	// CastOn_Struct: target, source, spell at 32
					{
						// a monster's spell on us, resisted or not: a root or a poison does no damage to notice at once
						int to = b[0] | (b[1] << 8), from = b[4] | (b[5] << 8);
						if (to == st.myId && from != st.myId && mobs.count(from))
						{
							BotLog(charname, st.zone, "action=MobCast by=%s(%d) level=%d spell=%d hp=%d%%", mobs[from].name.c_str(), from, mobs[from].level, b[32] | (b[33] << 8), myHp);
							lastHitTaken = NowMs();
							attackedBy(from);
						}
					}
					else if (p->opcode == kDeath && p->size >= 8)
					{
						int id = b[0] | (b[1] << 8), killer = b[4] | (b[5] << 8);
						if (id == st.myId)
						{
							hs.deaths++;
							forgetBuffs(charname);
							{
								// the zone names our corpse after the spawn id we had
								char mine[96];
								snprintf(mine, sizeof(mine), "%s's corpse%d", charname.c_str(), st.myId);
								NoteCorpse(st.zone, meX, meY, carried);
								if (carried) hs.corpseItems[mine] = carried;
								else hs.emptiedCorpses.insert(mine);	// nothing on it: not worth the walk
							}
							if (!recovering.empty())
								corpseFailed(recovering, "killed");	// killed while going back to it: something camps it
							if (!food.empty() || !drink.empty())
							{
								hs.corpseFood = food;	// what we carried stays on the corpse
								hs.corpseDrink = drink;
							}
							BotLog(charname, st.zone, "action=Killed by=%s(%d)", mobs.count(killer) ? mobs[killer].name.c_str() : "?", killer);
							if (killer == target && !beatenBy.count(killer))
								lostTo(killer);	// (a flight already counted it)
							hs.sayDeath = true;
							setState(Dead, "killed");
							died = true;
						}
						else if (players.count(id))
							forgetBuffs(players[id].name);
						else if (mobs.count(id))
						{
							mobs[id].alive = false;
							beatenBy.erase(id); ranFrom.erase(id);
							if (id == target && state != Dead && member)
							{
								// the leader loots; a member goes back to following
								BotLog(charname, st.zone, "action=Kill target=%s(%d) level=%d hits=%d hp=%d%% assist=1", mobs[id].name.c_str(), id, mobs[id].level, fightHits, myHp);
								attack(false);
								mobs.erase(id);
								setState(Seek, "assist done");
								target = 0;
							}
							else if (id == target && state != Dead)
							{
								hs.kills++;
								// ours (the death names us) and not green: experience must follow
								// another player standing by it was on it too (two bots often pick the same closest
								// prey): the zone gives the experience to whoever did the most damage, as in classic
								bool playerNear = false;
								for (std::map<int, Mobile>::iterator pl = players.begin(); pl != players.end() && !playerNear; ++pl)
									playerNear = pl->first != st.myId && pl->second.alive &&
										fabsf(pl->second.x - mobs[id].x) < 25 && fabsf(pl->second.y - mobs[id].y) < 25;
								if (killer == st.myId && !sharedTarget && !playerNear && mobs[id].level >= myLevel - 2 && myLevel < 50)
								{
									expectExpBy = NowMs() + 5000;
									expectExpFrom = mobs[id].name;
									expectExpLevel = mobs[id].level;
								}
								BotLog(charname, st.zone, "action=Kill target=%s(%d) level=%d hits=%d hp=%d%%", mobs[id].name.c_str(), id, mobs[id].level, fightHits, myHp);
								if (myHp >= 50 && hs.caution && ++hs.easyKills >= 10)
								{
									hs.caution--;
									hs.easyKills = 0;
									BotLog(charname, st.zone, "action=Caution levels=%d why=easy", hs.caution);
								}
								attack(false);
								uint32_t corpse = target;	// an NPC's corpse keeps its id
								z.Send(0x4e20, &corpse, sizeof(corpse));	// OP_LootRequest
								lootedItems = 0;
								setState(Loot, "it died");
							}
						}
					}
					else if (p->opcode == (int16)0xf520 && p->size >= 12 && (b[4] | (b[5] << 8)) == 16 && st.myId == 0)
						st.myId = b[8] | (b[9] << 8);
				}
				DeleteAll(got);
			}
			long now = NowMs();
			float step = speed * (now - lastTick) / 1000.0f;
			// a monster on its way: the zone tells where it is when it starts and when it arrives, and the client walks it in
			// between. (Two bots swung for half a minute at a rat gone 700 units farther.) Not onto us: it stops to fight
			for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
			{
				Mobile& m = it->second;
				if (!m.alive || m.anim <= 0 || !m.seen || now - m.seen > 180000 || (fabsf(m.x - meX) < 10 && fabsf(m.y - meY) < 10))
					continue;
				WalkOn(m.x, m.y, m.heading, m.anim, (now - std::max(lastTick, m.seen)) / 1000.0f);
				if (walker.solid)
				{
					float g = map.Ground(m.x, m.y, m.z + 8);
					if (g != BotMap::kNoGround && fabsf(g - m.z) < 20) m.z = g + 3;
				}
			}
			lastTick = now;
			bool underAttack = now - lastHitTaken < 6000;
			// unconscious: nothing to do but wait for the blow or the first point back
			if (knockedOut && state != Dead)
			{
				if (!downSince)
				{
					BotLog(charname, st.zone, "action=Unconscious target=%s hp=%d%%", mobs.count(target) ? mobs[target].name.c_str() : "-", myHp);
					attack(false);
					downSince = now;
				}
			}
			else if (downSince && state != Dead)
			{
				BotLog(charname, st.zone, "action=Awake after=%ld hp=%d%%", (now - downSince) / 1000, myHp);
				downSince = 0;
				setState(underAttack ? Seek : Rest, "awake");
			}
			if (expectExpBy && now > expectExpBy)
			{
				Anomaly(charname, st.zone, "exp_missing", "kill=%s level=%d my_level=%d grouped=%d", expectExpFrom.c_str(), expectExpLevel, myLevel, grouped ? 1 : 0);
				expectExpBy = 0;
			}
			if (now - lastPacket > 30000 && state != Dead && !silentSince)
			{
				Anomaly(charname, st.zone, "zone_silent", "seconds=%ld state=%s pending=%d our_side=%s", (now - lastPacket) / 1000, names[state],
					z.Pending(), z.Active() ? "up" : "gave_up");
				if (getenv("EQBOT_NETDEBUG"))
					z.DumpRecent();
				silentSince = lastPacket;
			}
			if (silentSince && lastPacket > silentSince)
				silentSince = 0;	// it talks again
			if (silentSince && now - silentSince > 60000 && state != Dead)
			{
				// The zone dropped us (it does after 15 resends of a packet we did not ack) and says nothing
				// more: log in again rather than walk alone for hours
				Anomaly(charname, st.zone, "session_lost", "silent_seconds=%ld state=%s", (now - silentSince) / 1000, names[state]);
				relog = true;
				state = Dead;
			}
			// chat: an answer from chatd goes out where it was asked for
			ChatLine said;
			if (chat.Take(said) && !said.text.empty() && state != Dead)
			{
				if (said.channel == "tell") SendChat(z, charname, 7, said.to, said.text);
				else if (said.channel == "say") SendChat(z, charname, 8, "", said.text);
				else if (said.channel == "ooc") SendChat(z, charname, 5, "", said.text);
				else if (said.channel == "group") gsay(said.text);
				BotLog(charname, st.zone, "action=Chat channel=%s to=%s source=%s ms=%ld text=%s", said.channel.c_str(),
				       said.to.empty() ? "-" : said.to.c_str(), said.source.c_str(), now - said.asked, said.text.c_str());
			}
			// EQBOT_LFG: a bot alone looks for a group on OOC (chatd keeps it to one line per interval)
			if (getenv("EQBOT_LFG") && !grouped && invitees.empty() && now - lastLfg > 60000 && state != Dead)
			{
				if (askLine("lfg", "ooc", ""))
					lastLfg = now;
			}
			if (hs.sayDeath && grouped && state != Dead && askLine("death", "group", ""))
				hs.sayDeath = false;
			if (!hs.helpCorpse.empty() && state != Dead)
			{
				char loc[80];
				snprintf(loc, sizeof(loc), ",\"loc\":\"%.0f, %.0f\"", hs.helpY, hs.helpX);	// as /loc shows it: y, x
				if (askLine("corpsehelp", "ooc", loc))
				{
					BotLog(charname, st.zone, "action=CorpseHelp corpse=%s loc=%.0f,%.0f", hs.helpCorpse.c_str(), hs.helpY, hs.helpX);
					hs.helpCorpse.clear();
				}
			}
			// Standing or sitting too, as the client does: the zone passes a still player's position on every 10 s, and only
			// when it gets one. Without, whoever comes near sees the bot where it was last (or no more).
			if (now - posSentAt > 2000 && state != Dead && !downSince)
				sendPos(meX, meY, false);
			// the living world's groups: they last as long as their members are together
			if (joins)
			{
				auto quit = [&](const std::string& who, const char* why) {
					unsigned char gq[60];	// GroupDisband_Struct: who leaves[15], then nothing the zone reads
					memset(gq, 0, sizeof(gq));
					strncpy((char*)gq, who.c_str(), 14);
					z.Send((int16)0x4420, gq, sizeof(gq));	// OP_GroupQuit
					BotLog(charname, st.zone, "action=GroupQuit name=%s why=%s", who.c_str(), why);
				};
				auto near = [&](const std::string& n) {
					int id = playerByName(n);
					return id && players[id].alive && fabsf(players[id].x - meX) < 1000 && fabsf(players[id].y - meY) < 1000;
				};
				member = grouped && leaderName != charname && !leaderName.empty();
				if (member)
				{
					if (near(leaderName)) leaderLostAt = 0;
					else if (!leaderLostAt) leaderLostAt = now;
					bool lost = leaderLostAt && now - leaderLostAt > 60000;
					if (lost || (hs.wantTown && !underAttack && IsBotName(leaderName)))
					{
						quit(charname, lost ? "leader_gone" : "town");
						grouped = member = false;
						members.clear(); medding.clear();
						leaderName.clear();
						leaderLostAt = 0;
					}
				}
				else if (!grouped)
				{
					members.clear(); medding.clear(); strayAt.clear();
				}
				invitees.assign(member ? members.end() : members.begin(), members.end());	// a leader waits for those it has
				for (size_t k = 0; k < invitees.size(); k++)
				{
					const std::string n = invitees[k];
					if (near(n)) { strayAt.erase(n); continue; }
					if (!strayAt.count(n)) strayAt[n] = now;
					if (now - strayAt[n] > 60000)	// dead, gone to town, or to sleep
					{
						quit(n, "member_gone");
						strayAt.erase(n); members.erase(n); medding.erase(n);
						if (members.empty()) { grouped = false; leaderName.clear(); }
					}
				}
				// (one sent away is no longer waited for: it was asked back at once, from the other end of the zone, every minute)
				invitees.assign(member ? members.end() : members.begin(), members.end());
				const bool go = partyCamp && grouped && IsBotName(leaderName) && Equipped(myLevel, worn.size(), worn.count(13) > 0) && (int)members.size() + 1 >= (atParty ? 2 : party);
				if (go != atParty)
				{
					atParty = go;
					if (!go && packsFull && getenv("EQBOT_TOWN") && (!hs.lastTown || now - hs.lastTown > 1200000))
						hs.wantTown = true;
					BotLog(charname, st.zone, "action=PartyCamp go=%d size=%d leader=%s", go, (int)members.size() + 1, leaderName.empty() ? "-" : leaderName.c_str());
					settle();
				}
				if (party > 1 && !member && !underAttack && !hs.wantTown && (state == Seek || state == Rest) && Equipped(myLevel, worn.size(), worn.count(13) > 0) && myLevel >= partyLevel &&
				    fabsf(meX - campX) < campRadius && fabsf(meY - campY) < campRadius)
				{
					bool healer = Heals(myClass);
					for (std::set<std::string>::iterator it = members.begin(); it != members.end(); ++it)
						if (int id = playerByName(*it)) healer = healer || Heals(players[id].cls);
					int whom = 0;
					float least = 1e30f;
					for (std::map<int, Mobile>::iterator it = players.begin(); it != players.end(); ++it)
					{
						const Mobile& p = it->second;
						float d = sqrtf((p.x - meX) * (p.x - meX) + (p.y - meY) * (p.y - meY));
						if (it->first == st.myId || !p.alive || !IsBotName(p.name) || members.count(p.name) || now - lastInvite[p.name] < 30000L * std::min(10, std::max(1, invited[p.name])) || p.level < partyLevel ||
						    fabsf(p.x - campX) > campRadius || fabsf(p.y - campY) > campRadius ||
						    !WorthInviting(myLevel, charname, (int)members.size() + 1, party, p.level, p.name, d, PullRank(myClass), PullRank(p.cls)))
							continue;
						if (!healer && !Heals(p.cls)) d += 1000;	// a group without a healer looks for one first
						if (d < least) { least = d; whom = it->first; }
					}
					if (whom)
					{
						invited[players[whom].name]++;	// (in a group already: the zone does not say. Asked again later and later)
						invite(whom, players[whom].name);
					}
				}
			}
			// leader: invite who is missing (again after a death or a disconnect)
			for (size_t k = 0; k < invitees.size(); k++)
			{
				const std::string& n = invitees[k];
				int id = playerByName(n);
				if (!id || members.count(n) || now - lastInvite[n] < 20000 || state == Dead)
					continue;
				invite(id, n);
			}
			// healer: the lowest group member under 60 %, in range. One who fights too (a shaman) first joins the fight, and in
			// it heals only as long as that gives back more than the monster takes: two of them healed each other to death,
			// one of them from 100 units away, and nobody hit
			if (!cleric && state != Fight) healedLast.clear();
			if (healGem >= 0 && grouped && state != Dead && state != Recover && !downSince && now >= castReady && (cleric || (state != Approach && state != Flee)))
			{
				int low = myMaxHp ? myHp : 100, lowId = st.myId;
				std::string lowName = charname;
				std::set<std::string> group = members;
				if (!leaderName.empty()) group.insert(leaderName);
				for (std::set<std::string>::iterator it = group.begin(); it != group.end(); ++it)
				{
					int id = playerByName(*it);
					if (!id) continue;
					const Mobile& o = players[id];
					float d = sqrtf((o.x - meX) * (o.x - meX) + (o.y - meY) * (o.y - meY));
					if (d < 100 && o.hp < low) { low = o.hp; lowId = id; lowName = *it; }
				}
				int under = !cleric && state == Fight ? 40 : 60;
				if (healedLast.count(lowName) && low <= healedLast[lowName])
					under = 0;
				if (low < under && cast(healGem, heal, lowId, lowName, "group member hurt") && !cleric && state == Fight)
					healedLast[lowName] = low;
			}
			// a healer in a group tells when it needs to meditate, and when it is back (the group waits
			// for its healer; a nuker out of mana just stops nuking)
			if (cleric && healGem >= 0 && grouped && maxMana > 0)
			{
				bool oom = medding.count(charname) > 0;
				if (!oom && myMana * 100 < maxMana * 30) { medding.insert(charname); gsay("oom, medding"); }
				else if (oom && myMana * 100 >= maxMana * 90) { medding.erase(charname); gsay("ready"); }
			}
			// what is that strong one like? Asked from afar, one a turn, as a player who considers all that passes
			for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
			{
				const Mobile& m = it->second;
				if (faction.count(it->first) || !isDanger(it->first) || (considered.count(it->first) && now - considered[it->first] < 5000) ||
				    fabsf(m.x - meX) > 250 || fabsf(m.y - meY) > 250)
					continue;
				considered[it->first] = now;
				consider(it->first);
				break;
			}
			// a dangerous NPC roams close (3 levels above us or more, not a guard, not known friendly):
			// step away before it notices us, as a player keeping an eye on a named that wanders
			bool avoided = false;
			if (!underAttack && !downSince && (state == Seek || state == Rest))
			{
				int dangerId = 0;
				float nearest = walker.solid ? 70 : keepAway;
				for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
				{
					float d = sqrtf((it->second.x - meX) * (it->second.x - meX) + (it->second.y - meY) * (it->second.y - meY));
					if (d < nearest && (member ? isDeadly(it->first) : isDanger(it->first)) && !otherFloor(it->second, meX, meY, meZ)) { nearest = d; dangerId = it->first; }
				}
				if (dangerId)
				{
					const Mobile& m = mobs[dangerId];
					float ax = meX - m.x, ay = meY - m.y, len = sqrtf(ax * ax + ay * ay);
					if (len < 1) { ax = meX - campX; ay = meY - campY; len = sqrtf(ax * ax + ay * ay); }
					if (len < 1) { ax = 1; ay = 0; len = 1; }
					float tx = meX + ax / len * 40, ty = meY + ay / len * 40;
					if (nearZoneLine(tx, ty)) { tx = campX; ty = campY; }
					if (now - lastAvoid > 10000)
					{
						BotLog(charname, st.zone, "action=Avoid target=%s(%d) level=%d dist=%.0f", m.name.c_str(), dangerId, m.level, nearest);
						lastAvoid = now;
					}
					sit(false);
					// a few steps aside, toward no place in particular: not worth a search in a dungeon
					bool search = walker.paths;
					walker.paths = search && !walker.solid;
					walkTo(tx, ty, meZ, step, 0);
					walker.paths = search;
					if (state == Rest)
						setState(Seek, "danger near");
					avoided = true;
				}
			}
			// EQBOT_TOWN_EVERY=<minutes>: a trip now and then to empty the packs, hungry or not
			if (!hs.wantTown && getenv("EQBOT_TOWN") && getenv("EQBOT_TOWN_EVERY") && now - std::max(hs.lastTown, start) > atol(getenv("EQBOT_TOWN_EVERY")) * 60000L)
				hs.wantTown = true;
			// no equipment and no corpse to fetch it from: what ten things looted sell for buys a weapon and some armor
			// (the money is there: at once, for want of a weapon)
			// (or for a spell of its new level, once an hour at most)
			if (!hs.wantTown && (!worn.count(13) && purse >= 1000 || worn.size() < 7 && hs.items - hs.itemsAtTown >= 10 ||
			                     Equipped(myLevel, worn.size(), worn.count(13) > 0) && !atParty && purse >= (myLevel < 9 ? 600 : 1500) && (!hs.lastTown || now - hs.lastTown > 3600000) && WantsSpells(myClass, myLevel, book)) &&
			    getenv("EQBOT_TOWN") && (!hs.lastTown || now - hs.lastTown > 1200000))
			{
				bool corpse = false;
				for (std::map<int, Mobile>::iterator it = myCorpses.begin(); it != myCorpses.end(); ++it)
					corpse = corpse || worthIt(it->second);
				hs.wantTown = !corpse;
			}
			if (hs.wantTown && !member && !underAttack && state == Seek && myMaxHp && myHp < 90)
				setState(Rest, "before the trip to town");	// the road is walked without fighting back: leave healthy
			if (hs.wantTown && !member && !underAttack && (state == Seek || state == Rest) && (!myMaxHp || myHp >= 90))
			{
				BotLog(charname, st.zone, "action=LeaveForTown hp=%d%% pos=%.0f,%.0f", myHp, meX, meY);
				sit(false);
				break;
			}
			if (!toMemorize.empty() && !avoided && !downSince && !underAttack && (state == Seek || state == Rest))
			{
				sit(true);
				if (!memorizeSince)
					memorizeSince = now;
				else if (now - memorizeSince > 4000)
				{
					const int gem = toMemorize[0].first;
					const BotSpell* sp = toMemorize[0].second;
					uint32_t m[3] = { (uint32_t)gem, (uint32_t)sp->id, 1 };	// MemorizeSpell_Struct: gem, spell, 1: from the book
					z.Send((int16)0x8221, m, sizeof(m));
					BotLog(charname, st.zone, "action=Memorize spell=%s gem=%d", sp->name, gem);
					gems[gem] = sp->id;
					memorizeSince = 0;
					prepareGems();
				}
				continue;
			}
			// the buffs, when nothing presses and the mana is there
			if (!buffGems.empty() && !avoided && !downSince && !underAttack && now >= castReady && (state == Seek || state == Rest) && myMana * 2 >= maxMana)
			{
				bool buffing = false;
				// us first, then those of our group who cannot cast it themselves
				std::vector<std::pair<int, std::string> > whom(1, std::make_pair(st.myId, charname));
				std::set<std::string> group = members;
				if (grouped && !leaderName.empty() && leaderName != charname) group.insert(leaderName);
				for (std::set<std::string>::iterator it = group.begin(); it != group.end(); ++it)
				{
					int id = playerByName(*it);
					if (id && players[id].alive && fabsf(players[id].x - meX) < 60 && fabsf(players[id].y - meY) < 60)
						whom.push_back(std::make_pair(id, *it));
				}
				for (size_t w = 0; w < whom.size() && !buffing; w++)
					for (std::map<int, int>::iterator it = buffGems.begin(); it != buffGems.end() && !buffing; ++it)
					{
						const BotSpell* sp = FindSpell(myClass, it->first);
						if (w && !BuffsOther(*sp, players[whom[w].first].cls, players[whom[w].first].level))
							continue;
						long& until = hs.buffUntil[std::make_pair(whom[w].second, it->first)];
						if (now >= until && cast(it->second, sp, whom[w].first, whom[w].second, w ? "buff for the group" : "buff"))
						{
							until = now + (sp->minutes - 1) * 60000L;
							buffing = true;
						}
					}
				if (buffing)
					continue;
			}
			if (!avoided && !downSince) switch (state)
			{
			case Seek:
			{
				target = 0;
				// a fight starts healthy; but a rest that healed nothing (famished, no food left) is not
				// tried again before things get worse: that bot sat for the whole session at 88%
				// (a member first joins its leader, and rests there)
				int away = member && grouped && following ? playerByName(leaderName) : 0;
				if (away && fabsf(players[away].x - meX) < 40 && fabsf(players[away].y - meY) < 40)
					away = 0;
				if (myMaxHp && myHp < (restUseless ? 50 : 90) && !underAttack && !away)
				{
					setState(Rest, "hurt");
					break;
				}
				if (myMaxHp && myHp < 50 && underAttack && !attackers.empty())
					break;	// hurt and hit: the attacker gets fought back (above), no new prey on top of it
				float best = 1e30f;
				int corpseId = 0, corpseHolds = -1;
				for (std::map<int, Mobile>::iterator it = myCorpses.begin(); it != myCorpses.end(); ++it)
				{
					int holds = holdsOf(it->second);
					if (holds <= corpseHolds || !worthIt(it->second))
						continue;
					// grouped, only a corpse near the leader: nobody goes alone across the zone
					int lid = member && grouped ? playerByName(leaderName) : 0;
					if ((!lid || fabsf(players[lid].x - it->second.x) + fabsf(players[lid].y - it->second.y) < 150) &&
					    !(hs.corpseRetryAt.count(it->second.name) && now < hs.corpseRetryAt[it->second.name]) &&
					    !nearDanger(it->second.x, it->second.y, it->second.z, 60))	// not while what killed us stands by it
						{ corpseId = it->first; corpseHolds = holds; }
				}
				if (corpseId && !underAttack)
				{
					target = corpseId;
					recovering = myCorpses[target].name;
					lootedItems = 0;
					setState(Recover, "our corpse is here");
					break;
				}
				if (member)
				{
					// never pull: follow the leader (or stay, after "camp")
					int lid = grouped ? playerByName(leaderName) : 0;
					if (lid && following)
						walkTo(players[lid].x, players[lid].y, players[lid].z, step, 8);
					else if (!lid && now - lastNoPrey > 30000)
					{
						BotLog(charname, st.zone, "action=NoLeader grouped=%d", grouped ? 1 : 0);
						lastNoPrey = now;
					}
					if (medding.count(charname) && !underAttack)
						setState(Rest, "oom");
					break;
				}
				if (!invitees.empty())
				{
					// pull only with the whole group near, healthy and with mana
					std::string why;
					for (size_t k = 0; k < invitees.size() && why.empty(); k++)
					{
						int id = playerByName(invitees[k]);
						if (!id || !members.count(invitees[k])) why = invitees[k] + "_not_in_group";
						else if (sqrtf((players[id].x - meX) * (players[id].x - meX) + (players[id].y - meY) * (players[id].y - meY)) > 60) why = invitees[k] + "_far";
						else if (players[id].hp < 80) why = invitees[k] + "_hurt";
					}
					if (why.empty() && !medding.empty()) why = *medding.begin() + "_medding";
					if (why.empty())
						waitSince = 0;
					else if (!waitSince)
						waitSince = now;
					if (!why.empty() && now - waitSince < 180000)	// 3 minutes at most, then hunt anyway
					{
						if (now - lastNoPrey > 30000) { BotLog(charname, st.zone, "action=Wait why=%s", why.c_str()); lastNoPrey = now; }
						break;
					}
				}
				int fighters = 1 + (int)members.size();	// (not those of our members who are away: dead, in town)
				if (joins)
					for (std::set<std::string>::iterator it = members.begin(); it != members.end(); ++it)
					{
						int id = playerByName(*it);
						fighters -= !(id && players[id].alive && players[id].hp >= 50 && fabsf(players[id].x - meX) < 150 && fabsf(players[id].y - meY) < 150);
					}
				bool alone = fighters < 2;
				int caution = std::max(hs.caution, BareCaution(myLevel, worn.size(), worn.count(13) > 0));
				int maxPrey = std::max(1, myLevel + (alone ? 0 : 2) - caution);	// white and below; a group takes yellow too
				for (std::map<int, Mobile>::iterator it = mobs.begin(); it != mobs.end(); ++it)
				{
					const Mobile& m = it->second;
					if (!m.alive || m.lost || skip.count(it->first) || !IsPreyName(m.name))
						continue;
					// hurt: someone's fight. We help bots with one of our level (or one above), as long as they are not enough
					bool team = !member && alone && TeamPrey(myLevel, m.level);
					int on = m.hp < 100 ? fightersOn(it->first) : 0;
					int solo = SoloMax(myLevel, nuke != 0, Heals(m.cls));
					int mates = alone && m.hp >= 100 && m.level > solo && m.level <= maxPrey + 1 ? matesNear(it->first) : 0;
					if (alone && m.hp >= 100 && m.level > solo && !mates)
						continue;
					// (three of us take on one of a level above: the giant moccasins where nobody is over level 7)
					if (m.level > maxPrey + (on || mates > 1 ? 1 : 0) || (m.hp < 100 && (!team || on < 1 || on >= kFighters)))
						continue;
					if (faction.count(it->first) && faction[it->first] > 0)
						continue;	// (asked when it was too strong for us)
					if (nearDanger(m.x, m.y, m.z, keepAway))
						continue;	// it would bring us next to a named that kills us
					float fromCamp = sqrtf((m.x - campX) * (m.x - campX) + (m.y - campY) * (m.y - campY));
					if (fromCamp > campRadius || nearZoneLine(m.x, m.y))
						continue;
					// close to us and to the camp (near the zone-in, guards help against what roams)
					float d = sqrtf((m.x - meX) * (m.x - meX) + (m.y - meY) * (m.y - meY)) + fromCamp;
					if (walker.solid)
						d += fabsf(m.z - meZ) * 4;	// another floor: far by foot
					// who is nearer has it: bots of one camp all went for the same rat, up to sixteen of them
					int nearer = 0;
					float mine = sqrtf((m.x - meX) * (m.x - meX) + (m.y - meY) * (m.y - meY));
					for (std::map<int, Mobile>::iterator pl = players.begin(); pl != players.end(); ++pl)
						if (pl->first != st.myId && pl->second.alive && !members.count(pl->second.name) &&
							sqrtf((m.x - pl->second.x) * (m.x - pl->second.x) + (m.y - pl->second.y) * (m.y - pl->second.y)) < mine)
							nearer++;
					if (team && nearer)
						nearer--;	// two are welcome
					int helpers = 0;	// who would come to its help
					for (std::map<int, Mobile>::iterator k = mobs.begin(); k != mobs.end(); ++k)
						if (k->first != it->first && k->second.alive && !ConsGreen(myLevel, k->second.level) &&
						    fabsf(k->second.x - m.x) < kHelpRange && fabsf(k->second.y - m.y) < kHelpRange && Kin(m.name, k->second.name))
							helpers++;
					if (helpers > HelpersAllowed(myLevel, fighters))
						continue;
					d = PreyCost(d, myLevel, m.level, nearer) + helpers * 200;
					if (d < best && !dangerOnTheWay(m.x, m.y)) { best = d; target = it->first; }
				}
				if (target)
				{
					sit(false);
					if (faction.count(target))
						setState(Approach, "closest prey");
					else
					{
						consider(target);
						setState(Consider, "closest prey");
					}
				}
				else
				{
					// nothing to hunt: stroll around the camp, as a player waiting for a respawn
					bool far = sqrtf((meX - campX) * (meX - campX) + (meY - campY) * (meY - campY)) > campRadius;	// on the way to it: run
					if (now - lastNoPrey > 30000 || walkTo(roamX, roamY, campZ, far ? step : step * 0.5f, 3) || noWay)
					{
						float a = (rand() % 360) * 3.14159f / 180, r = 30 + rand() % 120;
						roamX = campX + r * cosf(a);
						roamY = campY + r * sinf(a);
						if (walker.solid && fabsf(map.Ground(roamX, roamY, campZ + 8) - campZ) > 40)
						{
							roamX = campX; roamY = campY;	// in the rock
						}
						if (nearZoneLine(roamX, roamY) || nearDanger(roamX, roamY, campZ, keepAway)) { roamX = campX; roamY = campY; }
						if (now - lastNoPrey > 30000)
							BotLog(charname, st.zone, "action=NoPrey roam=%.0f,%.0f", roamX, roamY);
						lastNoPrey = now;
					}
				}
				break;
			}
			case Consider:
				if (faction.count(target))
				{
					int f = faction[target];
					if (f > 0)	// amiable or better (0x100 amiable ... 0x500 ally); 0 is indifferent
					{
						hs.refused++;
						skip.insert(target);
						BotLog(charname, st.zone, "action=Refuse target=%s(%d) faction=%d", mobs[target].name.c_str(), target, f);
						setState(Seek, "cons amiable or better");
					}
					else
						setState(Approach, "cons indifferent or worse");
				}
				else if (now - stateSince > 3000)
				{
					skip.insert(target);
					Anomaly(charname, st.zone, "consider_timeout", "target=%s(%d) level=%d", mobs[target].name.c_str(), target, mobs[target].level);
					setState(Seek, "no consider answer");
				}
				break;
			case Approach:
			case Fight:
			{
				if (!mobs.count(target) || !mobs[target].alive) { attack(false); setState(Seek, "prey gone"); break; }
				Mobile& m = mobs[target];
				if (state == Approach && !member && members.empty() && m.hp < 100 && !attackers.count(target) &&
				    (!TeamPrey(myLevel, m.level) || fightersOn(target) < 0 || fightersOn(target) >= kFighters))
				{
					setState(Seek, "someone else is on it");
					target = 0;
					break;
				}
				// a danger came between us and it (patrols walk through the camps), or our prey walked up to one. Not when it is on one
				// of ours: a leader gave way fourteen times in half a minute to the very bear that was killing its healer
				if (int by = state == Approach && !member && !underAttack && !attackers.count(target) && target != hitsOurs ? dangerOnTheWay(m.x, m.y) : 0)
				{
					BotLog(charname, st.zone, "action=GiveWay to=%s(%d) level=%d prey=%s(%d)", mobs[by].name.c_str(), by, mobs[by].level, m.name.c_str(), target);
					attack(false);
					setState(Seek, "danger on the way");
					target = 0;
					break;
				}
				if (state == Approach && approachId != target)
				{
					approachId = target;
					approachMs = 60000 + (long)(sqrtf((m.x - meX) * (m.x - meX) + (m.y - meY) * (m.y - meY)) / speed * 1500);	// (a camp may be 4000 units long)
				}
				if (state == Approach && now - stateSince > approachMs)
				{
					Anomaly(charname, st.zone, "unreachable", "target=%s(%d) at=%.0f,%.0f me=%.0f,%.0f", m.name.c_str(), target, m.x, m.y, meX, meY);
					skip.insert(target); setState(Seek, "too long to reach"); break;
				}
				// nobody there: it walked off before we came near enough for the zone to tell us (400 units)
				if (state == Fight && !fightHits && tooFar >= tooFarBefore + 3 && now - stateSince > 4000 && !underAttack && now - m.seen > 5000)
				{
					BotLog(charname, st.zone, "action=NotThere target=%s(%d) seen_ms_ago=%ld", m.name.c_str(), target, m.seen ? now - m.seen : -1L);
					m.lost = true;
					attack(false); setState(Seek, "nobody there"); target = 0; break;
				}
				if (state == Fight && now - std::max(stateSince, lastHitDealt) > 30000 && !(member && wizard))
				{
					Anomaly(charname, st.zone, "no_hit", "target=%s(%d) level=%d dist=%.1f too_far=%d cant_see=%d",
					        m.name.c_str(), target, m.level, sqrtf((m.x - meX) * (m.x - meX) + (m.y - meY) * (m.y - meY)), tooFar, cantSee);
					attack(false); skip.insert(target); setState(Seek, "no hit in 30 s"); break;
				}
				// (out of mana with the monster on it, it fights like the others)
				if (member && wizard && nukeGem >= 0 && !(attackers.count(target) && nuke && myMana < nuke->mana * 2))
				{
					// a wizard stays back and nukes, once the tank holds the mob (hurt, or 5 s into the fight)
					if (walkTo(m.x, m.y, m.z, step, 30))
					{
						if (state == Approach) { fightHits = 0; setState(Fight, "in range"); }
						if (m.hp < 95 || now - stateSince > 5000)
							cast(nukeGem, nuke, target, m.name, "assist");
					}
					break;
				}
				// alone, who wears cloth begins from afar: the monster takes a spell or two on its way to us
				if (state == Approach && !member && PullRank(myClass) == 3 && nuke && now >= castReady && !m.touched && m.hp > 30 &&
				    fabsf(m.x - meX) < 110 && fabsf(m.y - meY) < 110 && NukeNow(*nuke, heal, myMana, m.hp, ConsGreen(myLevel, m.level)) && NowMs() >= castUntil)
				{
					uint16_t t[2] = { (uint16_t)target, 0 };
					z.Send(kClientTarget, t, sizeof(t));
					sendPos(m.x, m.y, false);
					if (cast(nukeGem, nuke, target, m.name, "from afar"))
						break;
				}
				if (state == Fight && !members.empty() && now - lastAssistCall > 10000 && (!member || attackers.count(target)))
				{
					gsay(member && !bornMember && attackers.count(target) ? "help" : "assist");	// (a member's call is for what hit it)
					lastAssistCall = now;
				}
				// a heal in the fight costs the swings of its cast: worth it while it gives back more than the mob takes.
				// When the last one did not, we swing (two bots healed themselves to death against a giant moccasin)
				if (state == Fight && target != healsOn) { healsOn = target; healedAt = -1; }
				if (state == Fight && myMaxHp && myHp < 50 && now >= castReady && myHp > healedAt)
				{
					int before = myHp;
					if (castHeal("fighting")) { healedAt = before; break; }
				}
				// others hit it too and it has chosen us: run, they finish it behind our back (a bot stood there and died
				// with two others on the monster)
				bool helped = state == Fight && myMaxHp && myHp < 30 && m.hp > 5 && underAttack && fightersOn(target) > 0;
				// (once: it runs as fast as we do, and a bot ran from the same moccasin three times without a blow in between)
				if (helped ? ranFrom.insert(target).second : (state == Fight && myHp < 20 && m.hp > 50 && myMaxHp && beatenBy.insert(target).second))
				{
					float dx = meX - m.x, dy = meY - m.y, d = sqrtf(dx * dx + dy * dy) + 0.01f;
					fleeX = meX + dx / d * 150;
					fleeY = meY + dy / d * 150;
					attack(false);
					if (!helped)
						lostTo(target);
					fleeTo = 0;
					setState(Flee, helped ? "the others have it" : "losing");
					break;
				}
				// the attack of our class, as often as the client lets it go; and the monster that turned to one of ours, called back
				if (state == Fight && !closeIn && !backOff && fightHits > 0 && now - stateSince > 1000)
				{
					int reuse, type = SpecialAttack(myClass, myLevel, reuse);
					if (type && now >= specialReady)
					{
						uint32_t c[3] = { (uint32_t)target, 100, (uint32_t)type };	// CombatAbility_Struct
						z.Send((int16)0x5f21, c, sizeof(c));
						specialReady = now + reuse;
						hs.specials++;
					}
					if (Taunts(myClass) && onOther == target && now >= tauntReady && now - onOtherAt < 4000)
					{
						uint16_t t[6] = { (uint16_t)target, 0, (uint16_t)st.myId, 0, 0, 0 };	// ClientTaunt_Struct
						z.Send((int16)0x3b21, t, sizeof(t));
						tauntReady = now + 6000;
						BotLog(charname, st.zone, "action=Taunt target=%s(%d) hp=%d%%", m.name.c_str(), target, m.hp);
					}
				}
				// a nuke between the swings; a member lets its leader draw the monster first
				if (state == Fight && nuke && now >= castReady && !closeIn && !backOff && NukeNow(*nuke, heal, myMana, m.hp, ConsGreen(myLevel, m.level)) &&
				    (!member || m.hp < 95 || attackers.count(target)) && cast(nukeGem, nuke, target, m.name, "fighting"))
					break;
				if (closeIn)
				{
					// the zone says we are out of reach: step closer
					closeIn = false;
					walkTo(m.x, m.y, m.z, step, 1.5f);
					break;
				}
				if (backOff)
				{
					// the zone says we do not face it. Its position we know may be old (the zone sends
					// an NPC's moves rarely, a client extrapolates them): turn a quarter more each time,
					// and step back first if we stand right on it
					backOff = false;
					float dx = meX - m.x, dy = meY - m.y, d = sqrtf(dx * dx + dy * dy);
					if (d < 1)
					{
						if (d < 0.01f) { dx = 1; dy = 0; d = 1; }
						float bx = m.x + dx / d * 3, by = m.y + dy / d * 3, bz;
						if (!walker.solid || map.Walkable(meX, meY, map.Feet(meX, meY, meZ, zAbove), bx, by, BotWalker::kStepUp, BotWalker::kEye, bz))
						{
							meX = bx;
							meY = by;
						}
					}
					else
						headingOffset += 64;
					sendPos(m.x, m.y, false);
					break;
				}
				// 5 units away, inside the 10 of melee: positions travel as whole units, and at 2 units that
				// rounding turned the direction the zone computes by up to a quarter turn ("can't see your target")
				if (walkTo(m.x, m.y, m.z, step, 5) && state == Approach)
				{
					uint16_t t[2] = { (uint16_t)target, 0 };
					z.Send(kClientTarget, t, sizeof(t));
					attack(true);
					fightHits = 0;
					headingOffset = 0;
					// hurt before we came (another bot hit it, then fled or died): whoever did the most damage
					// is still on its hate list and gets the experience, as in classic EQ
					sharedTarget = mobs[target].touched || mobs[target].hp < 100;
					tooFarBefore = tooFar;
					setState(Fight, "in reach");
					waitSince = 0;
					if (!members.empty() && !member)
					{
						gsay("assist");
						lastAssistCall = NowMs();
						askLine("inc", "group", ",\"mob\":\"" + JsonEscape(m.name) + "\"");
					}
				}
				else if (noWay && state == Approach)
				{
					BotLog(charname, st.zone, "action=NoWay target=%s(%d) at=%.0f,%.0f,%.0f me=%.0f,%.0f,%.0f", m.name.c_str(), target, m.x, m.y, m.z, meX, meY, meZ);
					walker.Reset();
					skip.insert(target);
					setState(Seek, "no way to it");
				}
				break;
			}
			case Loot:
				if (now - stateSince > 2000)	// the items came right after the request
				{
					uint32_t corpse = target;
					z.Send(0x4f20, &corpse, sizeof(corpse));	// OP_EndLootRequest
					hs.loots++;
					hs.items += lootedItems;
					// (another looter emptied the corpse, and what spawned since may have its id: forgotten, it killed a
					// bot that did not see who was hitting it)
					if (mobs.count(target) && !mobs[target].alive)
						mobs.erase(target);
					setState(Rest, lootedItems ? "looted" : "nothing to loot");
					if (!members.empty() && !member) gsay("sit");
					target = 0;	// its id comes back with the next spawn: that one is not our prey
				}
				break;
			case Rest:
			{
				if (member && grouped && following && !underAttack && !medding.count(charname))
				{
					// do not stay behind: the leader went on
					int lid = playerByName(leaderName);
					if (lid && sqrtf((players[lid].x - meX) * (players[lid].x - meX) + (players[lid].y - meY) * (players[lid].y - meY)) > 40)
					{
						sit(false);
						setState(Seek, "leader left");
						break;
					}
				}
				if (myMaxHp && myHp < 70 && !sitting && castHeal("resting"))
					break;
				if (now < castUntil)
					break;
				sit(true);	// sitting is also how a caster meditates
				bool healed = myMaxHp ? myHp >= 95 : now - stateSince > 20000;
				// a caster waits for its mana too, while it still comes back
				// (who fights with a weapon too, only for some of it: it comes back slowly)
				if ((healGem >= 0 || nukeGem >= 0) && myMana * 100 < maxMana * (cleric || wizard ? 100 : 50) && now - std::max(lastManaRise, stateSince) < 30000)
					healed = false;
				if (medding.count(charname))
					healed = false;	// said "oom": rest until "ready"
				bool noUse = restUseless && myHp >= 50 && myHp <= restStartHp;	// the last rest healed nothing, nor does this one
				if (((healed || noUse) && now - stateSince > 5000) || now - stateSince > 180000)
				{
					sit(false);
					restUseless = !healed && myMaxHp && myHp <= restStartHp;
					setState(Seek, healed ? "rested" : "rested long enough");
					if (!members.empty() && !member) gsay("follow");
				}
				break;
			}
			case Flee:
			{
				// straight away from what beats us, or to who can help, then rest; one try per fight
				bool to = fleeTo && players.count(fleeTo);
				if (to) { fleeX = players[fleeTo].x; fleeY = players[fleeTo].y; }
				bool there = walkTo(fleeX, fleeY, to ? players[fleeTo].z : meZ, step * 1.5f, 5);
				if (there || noWay || now - stateSince > 20000)
				{
					if (!underAttack)
						beatenBy.clear();	// (running works: it may again)
					setState(underAttack ? Seek : Rest, to && there ? "with the others" : underAttack ? "could not get away" : "got away");
				}
				break;
			}
			case Recover:
			{
				Mobile& c = myCorpses[target];
				if (nearZoneLine(c.x, c.y)) { hs.emptiedCorpses.insert(c.name); myCorpses.erase(target); recovering.clear(); setState(Seek, "corpse by a zone line"); break; }
				if (now - stateSince > 120000)
				{
					std::string name = c.name;
					if (corpseFailed(name, "out_of_reach"))
						myCorpses.erase(target);
					recovering.clear();
					setState(Seek, "corpse out of reach");
					break;
				}
				if (!walkTo(c.x, c.y, c.z, step, 2))
				{
					if (noWay)
						stateSince -= 120000;	// out of reach, said above at the next pass
					break;
				}
				if (!c.alive)	// request sent: the items came right after it
				{
					if (now - recoverSentAt > 3000)
					{
						uint32_t corpse = target;
						z.Send(0x4f20, &corpse, sizeof(corpse));	// OP_EndLootRequest
						BotLog(charname, st.zone, "action=Recovered corpse=%s items=%d", c.name.c_str(), lootedItems);
						bool rationsBack = lootedItems && (!hs.corpseFood.empty() || !hs.corpseDrink.empty());
						if (rationsBack)
						{
							hs.corpseFood.clear();
							hs.corpseDrink.clear();
						}
						hs.recovered++;
						NoteCorpse(st.zone, c.x, c.y, 0);
						hs.emptiedCorpses.insert(c.name);
						recovering.clear();
						myCorpses.erase(target);
						target = 0;
						// the zone puts worn items back in their slots; what went to the packs is put on
						// at the next login (logging in again now would be refused for a minute)
						setState(Seek, lootedItems ? "corpse looted" : "corpse empty");
						if (lootedItems)
							settle();	// dressed again: back to the camp of its level
						if (rationsBack)
						{
							// the rations came back, but not to the slots they left: only a new login tells where
							// they are (the inventory is sent at zone-in). Worth the minute World makes us wait
							relog = true;
							state = Dead;
						}
					}
					break;
				}
				uint32_t corpse = target;
				z.Send(0x4e20, &corpse, sizeof(corpse));	// OP_LootRequest
				c.alive = false;	// asked
				recoverSentAt = now;
				break;
			}
			case Dead:
				break;
			}
			if (now - lastStatus >= 30000)
			{
				const char* label = state == Seek && member ? "Follow" : names[state];
				BotLog(charname, st.zone, "action=Status state=%s hp=%d%% mana=%d kills=%d assists=%d loots=%d items=%d exp=%ld deaths=%d group=%d through_wall=%d pos=%.0f,%.0f,%.0f",
				       label, myHp, myMana, hs.kills, hs.assists, hs.loots, hs.items, hs.expGained, hs.deaths, grouped || !members.empty() ? (int)members.size() + 1 : 0, hs.throughWall, meX, meY, meZ);
				lastStatus = now;
			}
		}
		if (state != Dead)
			attack(false);
		z.Disconnect();
		return true;
	}

	bool TownTrip(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	              const std::string& town, const std::string& linesFile);

	int Hunt(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname, int seconds)
	{
		long start = NowMs(), deadline = start + seconds * 1000L;
		HearTerm();
		HuntStats hs;
		int lives = 0;
		std::vector<long> deaths;
		while (NowMs() < deadline && !g_leave)
		{
			bool died = false, relog = false, in = false;
			for (int attempt = 0; attempt < 8 && !in && NowMs() < deadline && !g_leave; attempt++)
			{
				// World refuses a login for about a minute after the last one ended ("active character")
				if (attempt)
				{
					BotLog(charname, "-", "action=LoginRetry attempt=%d wait=15", attempt);
					if (attempt >= 3)
						Anomaly(charname, "-", "login_refused", "attempts=%d", attempt);
					long until = NowMs() + 15000;
					while (NowMs() < until && NowMs() < deadline && !g_leave)
					{
						struct timeval tv = { 0, 200000 };
						select(0, 0, 0, 0, &tv);
					}
				}
				in = HuntLife(host, user, pass, charname, deadline, hs, died, relog);
			}
			if (!in)
				break;
			if (hs.elsewhere)
				break;
			lives++;
			if (relog)
			{
				BotLog(charname, "-", "action=Relog why=equip");
				continue;
			}
			if (!died && hs.wantTown && NowMs() < deadline && !g_leave)
			{
				// milestone 5: to town and back, then a new life at the camp
				hs.wantTown = false;
				hs.lastTown = NowMs();
				hs.itemsAtTown = hs.items;
				hs.townTrips++;
				TownTrip(host, user, pass, charname, getenv("EQBOT_TOWN"), getenv("EQBOT_ZONELINES") ? getenv("EQBOT_ZONELINES") : "../botd/paths/zonelines.tsv");
				continue;
			}
			if (!died)
				break;
			deaths.push_back(NowMs());
			while (!deaths.empty() && NowMs() - deaths.front() > 600000) deaths.erase(deaths.begin());
			if (deaths.size() >= 3)
				Anomaly(charname, "-", "death_loop", "deaths_in_10_min=%d", (int)deaths.size());
			// the zone moves the dead to their bind point; a new login finds them there. Killed twice in ten
			// minutes: what did it still roams there (or followed us), so take a break as a player would
			int wait = deaths.size() >= 2 ? 300 : 15;
			BotLog(charname, "-", "action=Respawn wait=%d", wait);
			long until = NowMs() + wait * 1000L;
			while (NowMs() < until && NowMs() < deadline && !g_leave)
			{
				struct timeval tv = { 0, 200000 };
				select(0, 0, 0, 0, &tv);
			}
		}
		BotLog(charname, "-", "action=Done kills=%d assists=%d casts=%d loots=%d items=%d exp=%ld deaths=%d recovered=%d equipped=%d refused=%d hits=%d/%d specials=%d dmg=%d/%d lives=%d seconds=%.0f",
		       hs.kills, hs.assists, hs.casts, hs.loots, hs.items, hs.expGained, hs.deaths, hs.recovered, hs.equipped, hs.refused, hs.hitsDealt, hs.hitsTaken, hs.specials, hs.damageDealt, hs.damageTaken, lives,
		       (NowMs() - start) / 1000.0);
		return hs.elsewhere ? 3 : lives ? 0 : 1;	// 3: to be walked back to its camp's zone
	}

	// ---- cast: one spell from a gem on ourselves; the zone casts it (OP_ManaChange naming the spell,
	// OP_BeginCast) or refuses ----
	int Cast(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname, int gem, int spell)
	{
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		std::vector<Packet*> early = z.Poll(1500);
		KeepSpawnPackets(st, early);
		DeleteAll(early);
		unsigned char c[16];	// CastSpell_Struct: slot, spell, inventory slot (0xffff: a gem), target
		memset(c, 0, sizeof(c));
		c[0] = gem;
		c[2] = spell & 0xff; c[3] = spell >> 8;
		c[4] = 0xff; c[5] = 0xff;
		c[8] = st.myId & 0xff; c[9] = st.myId >> 8;
		z.Send((int16)0x7e21, c, sizeof(c));
		std::vector<Packet*> got = Collect(z, 4000, [](const std::vector<Packet*>&) { return false; });
		bool began = false;
		for (size_t i = 0; i < got.size(); i++)
		{
			const unsigned char* b = got[i]->pBuffer;
			if (got[i]->opcode == (int16)0xa920 && got[i]->size >= 6)	// BeginCast_Struct: caster id, spell id
				began = began || (b[4] | (b[5] << 8)) == spell;
			// ManaChange_Struct (new mana, spell): the caster's own sign that the spell went
			if (got[i]->opcode == (int16)0x7f21 && got[i]->size >= 4)
			{
				if (getenv("EQBOT_VERBOSE")) printf("       mana %d spell %d\n", b[0] | (b[1] << 8), b[2] | (b[3] << 8));
				began = began || (b[2] | (b[3] << 8)) == spell;
			}
		}
		for (size_t i = 0; i < got.size() && getenv("EQBOT_VERBOSE"); i++)
			if (got[i]->opcode != kMobUpdate)
				printf("       0x%04x %d bytes\n", (unsigned)(unsigned short)got[i]->opcode, (int)got[i]->size);
		std::vector<std::string> texts = Texts(got);
		for (size_t i = 0; i < texts.size(); i++)
			printf("       zone says: %s\n", texts[i].c_str());
		DeleteAll(got);
		char d[64];
		snprintf(d, sizeof(d), "spell %d from gem %d: %s", spell, gem, began ? "cast" : "not cast");
		Step(true, "cast", d);
		printf("CAST %s\n", began ? "started" : "refused");
		z.Disconnect();
		return 0;
	}

	// ---- tell: send a tell to a character and wait for its answer (milestone 4 check) ----
	int Tell(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	         const std::string& to, const std::string& text, int waitSec)
	{
		EqSession z;
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, z, st))
			return 1;
		std::vector<Packet*> early = z.Poll(1500);
		DeleteAll(early);
		long sent = NowMs();
		SendChat(z, charname, 7, to, text);
		std::string answer;
		while (answer.empty() && NowMs() - sent < waitSec * 1000L)
		{
			std::vector<Packet*> got = z.Poll(200);
			for (size_t i = 0; i < got.size(); i++)
			{
				const unsigned char* b = got[i]->pBuffer;
				if (got[i]->opcode == kChannelMessage && got[i]->size > 70 && b[66] == 7
				    && std::string((const char*)b + 32, strnlen((const char*)b + 32, 32)) == to)
					answer = std::string((const char*)b + 70, strnlen((const char*)b + 70, got[i]->size - 70));
			}
			DeleteAll(got);
		}
		char d[200];
		snprintf(d, sizeof(d), "%s answered after %ld ms: %s", to.c_str(), NowMs() - sent, answer.c_str());
		Step(!answer.empty(), "tell", answer.empty() ? to + ": no answer" : d);
		z.Disconnect();
		return answer.empty() ? 1 : 0;
	}

	// ---- travel: bots change zones (milestone 6) ----
	// Zone lines come from tools/botd/paths/zonelines.tsv (zonelines.sh): a point and its range, or an X/Y
	// line. The bot walks to the next zone's line; the zone answers OP_TeleportPC (another zone), the bot
	// asks OP_ZoneChange, the zone confirms with OP_ZoneChange and the zone's name, the bot goes back to
	// World with its login ticket, enters the world again and lands in the new zone.

	// Where to stand to cross a line, from where we are.
	void ZoneLineGoal(const ZoneLine& l, float meX, float meY, float& gx, float& gy)
	{
		float lo = l.minv ? l.minv + 5 : -1e9f, hi = l.maxv ? l.maxv - 5 : 1e9f;
		if (l.mode == 1)	// X line: x past the trigger, y within the bounds
		{
			gx = l.x + (l.x >= 0 ? 10 : -10);
			gy = std::min(std::max(meY, lo), hi);
		}
		else if (l.mode == 2)	// Y line
		{
			gy = l.y + (l.y >= 0 ? 10 : -10);
			gx = std::min(std::max(meX, lo), hi);
		}
		else
		{
			gx = l.x;
			gy = l.y;
		}
	}

	// What a bot on the road keeps an eye on: the mobs much stronger than it, where they are, and whether they attack
	// first (it considers them one by one, as a hunter does).
	struct Lookout
	{
		struct Seen { std::string name; int level; float x, y; bool alive; };
		std::map<int, Seen> mobs;
		std::map<int, int> faction;
		std::map<int, long> asked;
		int myLevel;
		Detour detour;
		explicit Lookout(int level) : myLevel(level) {}
		void Add(const std::vector<SpawnInfo>& spawns)
		{
			for (size_t i = 0; i < spawns.size(); i++)
				if (spawns[i].npc == 1)
				{
					mobs[spawns[i].id] = Seen{ spawns[i].name, spawns[i].level, spawns[i].x, spawns[i].y, true };
					faction.erase(spawns[i].id);
				}
		}
		void Hear(const Packet* p)
		{
			const unsigned char* b = p->pBuffer;
			if (p->opcode == kZoneSpawns)
				Add(DecodeSpawns(std::vector<std::vector<unsigned char> >(1, std::vector<unsigned char>(b, b + p->size))));
			else if (p->opcode == kNewSpawn && p->size >= 168)
			{
				std::vector<unsigned char> d(b, b + p->size);
				Decrypt(d, 0, 0x65e7, 9, 13, false);
				Add(std::vector<SpawnInfo>(1, ParseSpawn(&d[4])));
			}
			else if (p->opcode == kMobUpdate && p->size >= 4)
				for (size_t o = 4; o + 15 <= p->size; o += 15)
				{
					std::map<int, Seen>::iterator it = mobs.find(b[o] | (b[o + 1] << 8));
					if (it != mobs.end())
					{
						it->second.y = (short)(b[o + 5] | (b[o + 6] << 8));
						it->second.x = (short)(b[o + 7] | (b[o + 8] << 8));
					}
				}
			else if (p->opcode == kDeath && p->size >= 2 && mobs.count(b[0] | (b[1] << 8)))
				mobs[b[0] | (b[1] << 8)].alive = false;
			else if (p->opcode == (int16)0x3721 && p->size >= 12)
				faction[b[4] | (b[5] << 8)] = (int)(b[8] | (b[9] << 8) | (b[10] << 16) | ((unsigned)b[11] << 24));
		}
		std::string Name(int id) const { std::map<int, Seen>::const_iterator it = mobs.find(id); return it == mobs.end() ? "?" : it->second.name; }
		// Where to walk instead of straight to the goal, when a hostile one is on the way; asks about the ones ahead.
		bool Round(EqSession& z, int myId, float x, float y, float gx, float gy, float& tx, float& ty)
		{
			long now = NowMs();
			bool askedOne = false, walking = detour.Walking(x, y, now);
			float nearest = 1e9f;
			for (std::map<int, Seen>::iterator it = mobs.begin(); it != mobs.end(); ++it)
			{
				const Seen& m = it->second;
				float d = sqrtf((m.x - x) * (m.x - x) + (m.y - y) * (m.y - y));
				if (!m.alive || d > 400 || IsTownsfolkName(m.name) || !TooStrong(myLevel, m.level, !IsPreyName(m.name)))
					continue;
				if (!faction.count(it->first))
				{
					if (!askedOne && now - asked[it->first] > 5000)
					{
						unsigned char c[28];	// Consider_Struct
						memset(c, 0, sizeof(c));
						c[0] = myId & 0xff; c[1] = myId >> 8;
						c[4] = it->first & 0xff; c[5] = it->first >> 8;
						z.Send((int16)0x3721, c, sizeof(c));
						asked[it->first] = now;
						askedOne = true;
					}
					continue;	// (its answer comes before we do; the guards by Grobb's line sent bots back through it)
				}
				if (!AttacksFirst(faction[it->first]))
					continue;
				float ax, ay;
				if (!walking && d < nearest && !detour.Past(it->first, now) && PassRound(x, y, gx, gy, m.x, m.y, ax, ay))
				{
					nearest = d;
					detour.Start(it->first, ax, ay, x, y, kRunSpeed, now);
				}
			}
			tx = detour.x; ty = detour.y;
			return detour.id != 0;
		}
	};

	const int16 kZoneChange = (int16)0xa320;	// ZoneChange_Struct: char name[32], zone name[16], 20 bytes

	int TravelLegs(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	               EqSession*& z, ZoneState& st, const std::vector<std::string>& legs, const std::vector<ZoneLine>& lines);

	// "innothule,grobb": the zones to cross, one by one
	std::vector<std::string> Legs(const std::string& route)
	{
		std::vector<std::string> legs;
		for (size_t a = 0, b; a < route.size(); a = b + 1)
		{
			b = route.find(',', a);
			if (b == std::string::npos) b = route.size();
			if (b > a) legs.push_back(route.substr(a, b - a));
		}
		return legs;
	}

	int Travel(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	           const std::string& route, const std::string& linesFile)
	{
		std::vector<ZoneLine> lines = LoadZoneLines(linesFile);
		if (lines.empty()) { Step(false, "zone lines", "none in " + linesFile); return 1; }
		std::vector<std::string> legs = Legs(route);
		HearTerm();
		EqSession* z = new EqSession();
		ZoneState st;
		if (!EnterZone(host, user, pass, charname, *z, st)) { BotLog(charname, "-", "action=Login result=failed"); return 1; }
		int ok = TravelLegs(host, user, pass, charname, z, st, legs, lines);
		BotLog(charname, st.zone, "action=Done legs=%d of=%d", ok, (int)legs.size());
		z->Disconnect();
		delete z;
		return ok == (int)legs.size() ? 0 : 1;
	}

	// Walks to the zone line of each leg and changes zone; the session `z` and `st` are those of the last
	// zone reached. Returns the number of legs done.
	int TravelLegs(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	               EqSession*& z, ZoneState& st, const std::vector<std::string>& legs, const std::vector<ZoneLine>& lines)
	{
		int ok = 0;
		for (size_t leg = 0; leg < legs.size() && !g_leave; leg++)
		{
			const std::string& to = legs[leg];
			std::vector<unsigned char> pp = DecodeProfile(st.profile);
			float meX = 0, meY = 0, meZ = 0;
			if (pp.size() >= 2420) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); memcpy(&meZ, &pp[2416], 4); }
			int myId = st.myId;
			const ZoneLine* line = 0;
			float best = 1e30f;
			for (size_t i = 0; i < lines.size(); i++)
				if (lines[i].zone == st.zone && lines[i].target == to)
				{
					float gx, gy;
					ZoneLineGoal(lines[i], meX, meY, gx, gy);
					float d = (gx - meX) * (gx - meX) + (gy - meY) * (gy - meY);
					if (d < best) { best = d; line = &lines[i]; }
				}
			if (!line)
			{
				BotLog(charname, st.zone, "action=Travel result=no_line to=%s", to.c_str());
				break;
			}
			float gx, gy;
			ZoneLineGoal(*line, meX, meY, gx, gy);
			BotLog(charname, st.zone, "action=TravelTo to=%s line=%.0f,%.0f goal=%.0f,%.0f from=%.0f,%.0f dist=%.0f", to.c_str(), line->x, line->y,
			       gx, gy, meX, meY, sqrtf(best));
			long start = NowMs(), last = start, asked = 0;
			unsigned tick = 0;
			std::string confirmed;
			bool teleported = false;
			bool killed = false;
			BotMap map;
			BotWalker walker;
			const float zAbove = ZAbove(pp.size() > 57 ? pp[56] | (pp[57] << 8) : 0);
			if (!getenv("EQBOT_NOPATH"))	// turns alone get lost on a long road: without paths, straight as before
				LoadZoneMap(map, st.zone);
			for (size_t i = 0; i < lines.size(); i++)	// the other ways out of the zone: not through them
				if (lines[i].zone == st.zone && lines[i].mode == 0 && lines[i].target != to)
					map.lines.push_back(BotMap::Line{ lines[i].x, lines[i].y, lines[i].range + 3 });
			float feet = map.Feet(meX, meY, meZ, zAbove);
			Lookout lookout(pp.size() > 60 ? pp[60] : 1);
			lookout.Add(DecodeSpawns(st.spawnPackets));
			int avoided = 0;
			while (NowMs() - start < 600000 && confirmed.empty() && !killed && !(g_leave && !teleported))	// (asked to leave between two zones: arrive first)
			{
				// the whole quarter second, not until the first packet: a position sent per packet received, with two
				// bots on the road, was a loop between them (each position is relayed to the other) that reached
				// 800 positions a second for every player in the zone
				std::vector<Packet*> got = z->PollFor(250);
				for (size_t i = 0; i < got.size(); i++)
				{
					const Packet* p = got[i];
					const unsigned char* b = p->pBuffer;
					lookout.Hear(p);
					if (p->opcode == (int16)0xf520 && p->size >= 12 && (b[4] | (b[5] << 8)) == 16 && myId == 0)
						myId = b[8] | (b[9] << 8);
					else if (p->opcode == kDeath && p->size >= 8 && myId && (b[0] | (b[1] << 8)) == myId)
					{
						int killer = b[4] | (b[5] << 8);
						std::string by = lookout.Name(killer);
						BotLog(charname, st.zone, "action=Killed on_the_road=1 to=%s at=%.0f,%.0f by=%s(%d)", to.c_str(), meX, meY, by.c_str(), killer);
						killed = true;
					}
					else if (p->opcode == (int16)0x4d21 && p->size >= 44)	// TeleportPC: the zone sends us elsewhere
					{
						std::string dest((const char*)b, strnlen((const char*)b, 16));
						if (dest != st.zone && !teleported)
						{
							teleported = true;
							BotLog(charname, st.zone, "action=ZoneLine to=%s at=%.0f,%.0f", dest.c_str(), meX, meY);
							unsigned char zc[68];
							memset(zc, 0, sizeof(zc));
							strncpy((char*)zc, charname.c_str(), 31);
							strncpy((char*)zc + 32, dest.c_str(), 15);
							z->Send(kZoneChange, zc, sizeof(zc));
							asked = NowMs();
						}
					}
					else if (p->opcode == kZoneChange && p->size >= 48)	// the zone's answer: where we go, or nothing
					{
						std::string dest((const char*)b + 32, strnlen((const char*)b + 32, 16));
						if (dest.empty())
						{
							BotLog(charname, st.zone, "action=ZoneChange result=refused");
							teleported = false;
						}
						else
							confirmed = dest;
					}
				}
				DeleteAll(got);
				long now = NowMs();
				float step = kRunSpeed * (now - last) / 1000.0f;
				last = now;
				if (!teleported)
				{
					float dx = gx - meX, dy = gy - meY, d = sqrtf(dx * dx + dy * dy);
					bool walking = d > 1;
					if (walking && map.Loaded())
					{
						float wx = gx, wy = gy;
						bool round = lookout.Round(*z, myId, meX, meY, gx, gy, wx, wy);
						if (round && lookout.detour.id != avoided)
							BotLog(charname, st.zone, "action=PassRound of=%s(%d) level=%d pos=%.0f,%.0f by=%.0f,%.0f", lookout.Name(lookout.detour.id).c_str(), lookout.detour.id,
							       lookout.mobs[lookout.detour.id].level, meX, meY, wx, wy);
						if (round) avoided = lookout.detour.id;
						else { wx = gx; wy = gy; }
						BotWalker::Step r = walker.Walk(map, meX, meY, feet, wx, wy, std::min(step, d), now);
						if (r.search)
							BotLog(charname, st.zone, "action=%s to=%.0f,%.0f points=%d ms=%ld", r.search > 0 ? "Path" : "NoPath", wx, wy, r.points, r.ms);
						if (r.through && line->mode == 0) meZ = line->z;
						else meZ = feet + zAbove;
					}
					else if (walking)
					{
						float s2 = std::min(step, d);
						meX += dx / d * s2;
						meY += dy / d * s2;
						if (line->mode == 0) meZ = line->z;
					}
					else
					{
						// on the spot and nothing came: step around inside the range
						float a = (rand() % 360) * 3.14159f / 180;
						gx = (line->mode == 0 ? line->x : gx) + cosf(a) * std::max(1.0f, line->range * 0.5f);
						gy = (line->mode == 0 ? line->y : gy) + sinf(a) * std::max(1.0f, line->range * 0.5f);
					}
					unsigned char u[15];
					memset(u, 0, sizeof(u));
					short y = (short)meY, x = (short)meX, zz = (short)(meZ * 10);
					u[0] = myId & 0xff; u[1] = myId >> 8;
					u[2] = walking ? kRunAnim : 0;
					u[3] = HeadingTowards(meX, meY, gx, gy);
					memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
					u[11] = walking ? ((++tick & 1) ? 1 : 2) : 0;
					z->Send(kClientUpdate, u, sizeof(u));
				}
				else if (now - asked > 15000)
				{
					BotLog(charname, st.zone, "action=ZoneChange result=no_answer");
					teleported = false;
				}
			}
			if (killed)
				break;	// the zone sends the dead to their bind point: not a leg done
			if (confirmed.empty())
			{
				BotLog(charname, st.zone, "action=Travel result=%s to=%s pos=%.0f,%.0f", g_leave ? "leaving" : "timeout", to.c_str(), meX, meY);
				break;
			}
			// back to World with the ticket, into the new zone
			std::string from = st.zone;
			long t0 = NowMs();
			z->Disconnect();
			delete z;
			z = new EqSession();
			st = ZoneState();
			reuseWorldTicket = true;
			bool in = EnterZone(host, user, pass, charname, *z, st);
			reuseWorldTicket = false;
			if (!in || st.zone != confirmed)
			{
				BotLog(charname, "-", "action=Zoned result=failed from=%s to=%s landed=%s", from.c_str(), confirmed.c_str(), st.zone.c_str());
				break;
			}
			std::vector<unsigned char> npp = DecodeProfile(st.profile);
			float nx = 0, ny = 0;
			if (npp.size() >= 2420) { memcpy(&ny, &npp[2408], 4); memcpy(&nx, &npp[2412], 4); }
			BotLog(charname, st.zone, "action=Zoned from=%s to=%s ms=%ld pos=%.0f,%.0f", from.c_str(), st.zone.c_str(), NowMs() - t0, nx, ny);
			ok++;
		}
		return ok;
	}

	// ---- milestone 5: a trip to town ----
	// From where the bot stands: the zone line to `town`, the merchants there (closest first, six at most):
	// the first that opens buys what the packs hold (everything but food and drink); each is asked for a
	// stack of the cheapest food and drink it sells until we have both; then back to the zone we came from.
	// One line per step: TownSell, TownBuy, Town, TownBack. Returns true when the bot is back in its hunting zone.
	// The road is walked without fighting back (the bot leaves healthy); killed on it, the trip is over.
	bool TownTrip(const std::string& host, const std::string& user, const std::string& pass, const std::string& charname,
	              const std::string& town, const std::string& linesFile)
	{
		std::vector<ZoneLine> lines = LoadZoneLines(linesFile);
		EqSession* z = new EqSession();
		ZoneState st;
		bool in = false;
		for (int attempt = 0; attempt < 8 && !in && !g_leave; attempt++)
		{
			if (attempt)	// World refuses a login for about a minute after the last one ended
			{
				long until = NowMs() + 15000;
				while (NowMs() < until && !g_leave) { struct timeval tv = { 0, 200000 }; select(0, 0, 0, 0, &tv); }
				delete z;
				z = new EqSession();
				st = ZoneState();
			}
			in = EnterZone(host, user, pass, charname, *z, st);
		}
		if (!in) { BotLog(charname, "-", "action=Town result=login_failed"); delete z; return false; }
		std::string home = st.zone;
		std::vector<std::string> there = Legs(town), back;	// the town, or the way there when it is not next door
		for (size_t i = there.size(); i-- > 1;)
			back.push_back(there[i - 1]);
		back.push_back(home);
		if (lines.empty() || TravelLegs(host, user, pass, charname, z, st, there, lines) != (int)there.size())
		{
			BotLog(charname, st.zone, "action=Town result=not_reached town=%s", town.c_str());
			z->Disconnect();
			delete z;
			return false;
		}
		std::vector<unsigned char> pp = DecodeProfile(st.profile);
		float meX = 0, meY = 0, meZ = 0;
		if (pp.size() >= 2420) { memcpy(&meY, &pp[2408], 4); memcpy(&meX, &pp[2412], 4); memcpy(&meZ, &pp[2416], 4); }
		std::vector<Packet*> early = z->Poll(1500);
		for (size_t i = 0; i < early.size(); i++)
			if (early[i]->opcode == (int16)0xf520 && early[i]->size >= 12 && (early[i]->pBuffer[4] | (early[i]->pBuffer[5] << 8)) == 16 && st.myId == 0)
				st.myId = early[i]->pBuffer[8] | (early[i]->pBuffer[9] << 8);
		DeleteAll(early);
		const int townClass = pp.size() > 58 ? pp[58] : 0, townLevel = pp.size() > 60 ? pp[60] : 1;
		std::set<int> book;	// the spells we know, and those we buy here
		for (int k = 0; k < 256 && pp.size() >= 2406; k++)
			book.insert(pp[1878 + k * 2] | (pp[1879 + k * 2] << 8));
		// what to sell: the packs (22-29) and what is in bags (250-329), but the bags, food (14) and drink (15)
		std::vector<int> toSell;
		bool haveFood = false, haveDrink = false;
		std::map<int, std::vector<unsigned char> > items = InventoryItems(st.inventory);
		for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end(); ++i)
		{
			if (i->second.size() < 220)
				continue;
			int type = i->second[194];
			if (!InPacks(i->first)) continue;
			if (type == 14) haveFood = true;
			else if (type == 15) haveDrink = true;
			else if (WantsScroll(townClass, townLevel, book, ScrollSpell(&i->second[0], i->second.size())))
				;	// (not scribed yet)
			else if (i->second[129] != 1) toSell.push_back(i->first);	// the bags stay: they are the packs' room
		}
		std::vector<SpawnInfo> merchants;
		std::vector<SpawnInfo> spawns = DecodeSpawns(st.spawnPackets);
		for (size_t i = 0; i < spawns.size(); i++)
			if (spawns[i].npc == 1 && (spawns[i].cls == 41 || spawns[i].cls == 32))	// Sony's 41; our MERCHANT is 32
				merchants.push_back(spawns[i]);
		// merchants known to sell what we need, in this order, before the closest ones: food, then weapons and armor
		// (Rosdaria_Sepria/wizard: only wizards go to that one; /cleric+paladin: these two)
		std::vector<std::string> named = Legs(getenv("EQBOT_TOWN_NPC") ? getenv("EQBOT_TOWN_NPC") : ""), prefer;
		for (size_t i = 0; i < named.size(); i++)
			if (ForClass(named[i], ClassName(townClass)))
				prefer.push_back(named[i].substr(0, named[i].find('/')));
		auto rank = [&](const SpawnInfo& m) {
			for (size_t i = 0; i < prefer.size(); i++)
				if (m.name.compare(0, prefer[i].size(), prefer[i]) == 0) return i;
			return prefer.size();
		};
		std::sort(merchants.begin(), merchants.end(), [&](const SpawnInfo& a, const SpawnInfo& b) {
			size_t pa = rank(a), pb = rank(b);
			if (pa != pb) return pa < pb;
			return (a.x - meX) * (a.x - meX) + (a.y - meY) * (a.y - meY) < (b.x - meX) * (b.x - meX) + (b.y - meY) * (b.y - meY); });
		unsigned tick = 0;
		auto send = [&](bool walking, float tx, float ty) {
			unsigned char u[15];
			memset(u, 0, sizeof(u));
			short y = (short)meY, x = (short)meX, zz = (short)(meZ * 10);
			u[0] = st.myId & 0xff; u[1] = st.myId >> 8;
			u[2] = walking ? kRunAnim : 0;
			u[3] = HeadingTowards(meX, meY, tx, ty);
			memcpy(u + 5, &y, 2); memcpy(u + 7, &x, 2); memcpy(u + 9, &zz, 2);
			u[11] = walking ? ((++tick & 1) ? 1 : 2) : 0;
			z->Send(kClientUpdate, u, sizeof(u));
		};
		BotMap map;
		BotWalker walker;
		const float zAbove = ZAbove(pp.size() > 57 ? pp[56] | (pp[57] << 8) : 0);
		if (!getenv("EQBOT_NOPATH"))	// without paths, straight to the merchants as before
			LoadZoneMap(map, st.zone);
		float feet = map.Feet(meX, meY, meZ, zAbove);
		int sold = 0, visited = 0, bought = 0;
		float power = items.count(13) ? WeaponPower(&items[13][0], items[13].size()) : 0;	// of the weapon in hand (0: none, or one for both hands)
		bool didSell = toSell.empty();
		// the purse (platinum, gold, silver, copper on us at 2460) and the worn slots that are taken: what is left
		// after the meals fills the empty ones
		long purse = 0;
		if (pp.size() >= 2476)
		{
			uint32_t coins[4];
			memcpy(coins, &pp[2460], sizeof(coins));
			purse = coins[0] * 1000L + coins[1] * 100L + coins[2] * 10L + coins[3];
		}
		const int myClass = pp.size() > 58 ? pp[58] : 0, myRace = pp.size() > 57 ? pp[56] | (pp[57] << 8) : 0;
		std::set<int> worn;
		for (std::map<int, std::vector<unsigned char> >::iterator i = items.begin(); i != items.end(); ++i)
			if (i->first >= 1 && i->first <= 21)
				worn.insert(i->first);
		const long purseBefore = purse;
		const int wornBefore = (int)worn.size();
		for (size_t m = 0; m < merchants.size() && visited < 6 + (int)prefer.size() && !g_leave; m++)
		{
			const SpawnInfo& mer = merchants[m];
			// the errands are done, but for the clothes: only a merchant known for them, and with some money
			if (didSell && haveFood && haveDrink && (rank(mer) == prefer.size() || (EmptyBuySlots(worn) == 0 && !WantsWeapon(power, purse) && !WantsSpells(townClass, townLevel, book)) || purse < 100))
				break;
			if (visited >= 6 && rank(mer) == prefer.size())
				break;
			visited++;
			long last = NowMs(), walkStart = last;
			int throughs = 0;	// steps that went through something (a wall, a counter)
			walker.Reset();
			while (NowMs() - walkStart < 240000 && !g_leave)	// to it (round what stands in the way, with a map), 20 units a second, stop 4 away
			{
				{ std::vector<Packet*> g = z->PollFor(250); DeleteAll(g); }	// the whole time, as on the road
				long now = NowMs();
				float dx = mer.x - meX, dy = mer.y - meY, d = sqrtf(dx * dx + dy * dy), step = kRunSpeed * (now - last) / 1000.0f;
				last = now;
				if (d <= 4) break;
				float s = std::min(step, d - 3);
				if (map.Loaded())
				{
					BotWalker::Step r = walker.Walk(map, meX, meY, feet, mer.x, mer.y, s, now);
					if (r.search)
						BotLog(charname, st.zone, "action=%s to=%s points=%d ms=%ld", r.search > 0 ? "Path" : "NoPath", mer.name.c_str(), r.points, r.ms);
					meZ = r.through ? mer.z : feet + zAbove;
					throughs += r.through;
				}
				else
				{
					meX += dx / d * s; meY += dy / d * s; meZ = mer.z;
				}
				send(true, mer.x, mer.y);
			}
			BotLog(charname, st.zone, "action=TownWalk merchant=%s secs=%ld through=%d map=%d", mer.name.c_str(), (NowMs() - walkStart) / 1000, throughs, map.Loaded() ? 1 : 0);
			send(false, mer.x, mer.y);
			if (g_leave)
				break;
			uint16_t aim[2] = { (uint16_t)mer.id, 0 };
			z->Send(kClientTarget, aim, sizeof(aim));
			unsigned char click[16];	// OP_ShopRequest: Merchant_Click_Struct (entity id, player id, 4 bytes, price multiplier)
			memset(click, 0, sizeof(click));
			click[0] = mer.id & 0xff; click[1] = mer.id >> 8;
			z->Send(0x0b20, click, sizeof(click));
			std::vector<Packet*> shop = Collect(*z, 3000, [](const std::vector<Packet*>&) { return false; });
			bool opened = false;
			int foodSlot = -1, drinkSlot = -1, foodCost = 0x7fffffff, drinkCost = 0x7fffffff, foodItem = 0, drinkItem = 0;
			float asks = 1;	// what the merchant multiplies the prices by (charisma, standing), and divides them by when it buys
			std::vector<Offer> offers;
			std::vector<std::pair<Offer, int> > scrolls;	// and the spell each holds
			for (size_t i = 0; i < shop.size(); i++)
			{
				const Packet* p = shop[i];
				if (p->opcode == 0x0b20 && p->size >= 9 && p->pBuffer[8] == 1)
				{
					opened = true;
					if (p->size >= 16) memcpy(&asks, p->pBuffer + 12, 4);
					if (!(asks >= 0.5f && asks <= 20)) asks = 2;	// no number there: a dear one
				}
				if (p->opcode != 0x0c20 || p->size < 5 + 220)
					continue;
				const unsigned char* it = p->pBuffer + 5;	// OP_ShopItem: the Item_Struct after 5 bytes
				int cost = it[140] | (it[141] << 8) | (it[142] << 16) | (it[143] << 24), type = it[194];
				int slot = (short)(it[134] | (it[135] << 8)), nr = it[130] | (it[131] << 8);
				if (type == 14 && cost > 0 && cost < foodCost) { foodCost = cost; foodSlot = slot; foodItem = nr; }
				if (type == 15 && cost > 0 && cost < drinkCost) { drinkCost = cost; drinkSlot = slot; drinkItem = nr; }
				int spell = ScrollSpell(it, p->size - 5);
				if (spell && cost > 0)
					scrolls.push_back(std::make_pair(Offer{ slot, nr, cost, 0 }, spell));
				if (CanWear(it, 220, myClass, myRace))
				{
					Offer o = { slot, nr, cost, 0, WeaponPower(it, 220) };
					for (int w = 1; w <= 21; w++)
						if (FitsSlot(it, 220, w)) o.slots |= 1u << w;
					// a weapon for both hands (types 1, 4 and 35) would push out what the other one holds
					if ((type == 1 || type == 4 || type == 35) && worn.count(14)) o.slots &= ~(1u << 13);
					if (o.slots) offers.push_back(o);
				}
			}
			for (size_t i = 0; i < offers.size(); i++)
				offers[i].cost = (int)(offers[i].cost * asks + 1);
			DeleteAll(shop);
			if (!opened)
			{
				BotLog(charname, st.zone, "action=TownShop merchant=%s result=closed", mer.name.c_str());
				continue;
			}
			auto trade = [&](int16 opcode, int slot, int qty, int& gotQty, int& gotCost) {
				unsigned char b[20];	// Merchant_Purchase_Struct: npc, player, slot at 8, quantity at 12, cost at 16
				memset(b, 0, sizeof(b));
				b[0] = mer.id & 0xff; b[1] = mer.id >> 8;
				b[4] = st.myId & 0xff; b[5] = st.myId >> 8;
				b[8] = slot & 0xff; b[9] = (slot >> 8) & 0xff;
				b[12] = (unsigned char)qty;
				z->Send(opcode, b, sizeof(b));
				std::vector<Packet*> r = Collect(*z, 2500, [&](const std::vector<Packet*>& g) {
					for (size_t i = 0; i < g.size(); i++) if (g[i]->opcode == opcode) return true;
					return HasText(g, "afford"); });
				gotQty = gotCost = -1;
				for (size_t i = 0; i < r.size(); i++)
					if (r[i]->opcode == opcode && r[i]->size >= 20)
					{
						gotQty = r[i]->pBuffer[12];
						gotCost = r[i]->pBuffer[16] | (r[i]->pBuffer[17] << 8) | (r[i]->pBuffer[18] << 16) | (r[i]->pBuffer[19] << 24);
					}
				DeleteAll(r);
			};
			if (!didSell)
			{
				std::set<int> emptied;
				auto sell = [&](int slot, int nr) {
					int q, cost;
					trade(0x2820, slot, 20, q, cost);	// OP_ShopPlayerSell: the zone caps the quantity at what the slot holds
					BotLog(charname, st.zone, "action=TownSell merchant=%s slot=%d item=%d qty=%d", mer.name.c_str(), slot, nr, q);	// (the zone echoes the request: no price in it)
					if (q >= 0)
					{
						sold++;
						emptied.insert(slot);
						const std::vector<unsigned char>& it = items.count(slot) ? items[slot] : items[330 + slot % 10];
						if (it.size() >= 220)
							purse += (long)((it[140] | (it[141] << 8) | (it[142] << 16) | (it[143] << 24)) / asks) * std::max(1, q);
					}
				};
				for (size_t i = 0; i < toSell.size(); i++)
					sell(toSell[i], items[toSell[i]][130] | (items[toSell[i]][131] << 8));
				// What lies on the cursor (looted with the packs full; the zone moves nothing out of a bag
				// there) goes to a pack slot the sale freed, else, a bag, takes the place of a pack bag the
				// sale emptied (the zone swaps the two, with what they hold). What it holds is sold in turn.
				if (items.count(0) && items[0].size() >= 214)
				{
					int to = 0;
					for (int p = 22; p <= 29 && !to; p++)
						if (!items.count(p) || emptied.count(p))
							to = p;
					for (int p = 22; p <= 29 && !to && items[0][129] == 1; p++)
					{
						if (!items.count(p) || items[p].size() < 214 || items[p][129] != 1)
							continue;
						bool empty = true;
						for (int k = 0; k < 10 && empty; k++)
							empty = !items.count(250 + (p - 22) * 10 + k) || emptied.count(250 + (p - 22) * 10 + k);
						if (empty)
							to = p;
					}
					BotLog(charname, st.zone, "action=TownStow item=%d to=%d swap=%d", items[0][130] | (items[0][131] << 8), to, to && items.count(to) && !emptied.count(to) ? 1 : 0);
					if (to)
					{
						MoveItem(*z, kCursor, (uint32_t)to);
						{ std::vector<Packet*> g = Collect(*z, 600, [](const std::vector<Packet*>&) { return false; }); DeleteAll(g); }
						for (int k = 0; k < 10; k++)
						{
							if (!items.count(330 + k) || items[330 + k].size() < 220)
								continue;
							int type = items[330 + k][194];
							if (type == 14) haveFood = true;
							else if (type == 15) haveDrink = true;
							else sell(250 + (to - 22) * 10 + k, items[330 + k][130] | (items[330 + k][131] << 8));
						}
					}
				}
				didSell = true;
			}
			// A little of each first (5, or what the purse allows: the zone says "You cannot afford that"),
			// then up to a stack of 20 with what is left
			auto buy = [&](int slot, int item, const char* what, const int* tries, int n) {
				for (int k = 0; k < n; k++)
				{
					int q, cost;
					trade(0x2720, slot, tries[k], q, cost);	// OP_ShopPlayerBuy
					if (q > 0)
					{
						BotLog(charname, st.zone, "action=TownBuy merchant=%s what=%s item=%d qty=%d copper=%d", mer.name.c_str(), what, item, q, cost);
						purse -= std::max(0, cost);
						return true;
					}
				}
				return false;
			};
			static const int first[] = { 5, 2, 1 }, more[] = { 15, 10, 5 };
			bool gotDrink = !haveDrink && drinkSlot >= 0 && buy(drinkSlot, drinkItem, "drink", first, 3);
			bool gotFood = !haveFood && foodSlot >= 0 && buy(foodSlot, foodItem, "food", first, 3);
			if (gotFood) buy(foodSlot, foodItem, "food", more, 3);
			if (gotDrink) buy(drinkSlot, drinkItem, "drink", more, 3);
			if (!haveDrink && drinkSlot >= 0 && !gotDrink) BotLog(charname, st.zone, "action=TownBuy merchant=%s what=drink item=%d qty=0 why=cannot_afford", mer.name.c_str(), drinkItem);
			if (!haveFood && foodSlot >= 0 && !gotFood) BotLog(charname, st.zone, "action=TownBuy merchant=%s what=food item=%d qty=0 why=cannot_afford", mer.name.c_str(), foodItem);
			haveDrink = haveDrink || gotDrink;
			haveFood = haveFood || gotFood;
			// Something for each empty worn slot (the zone puts a purchase on by itself when its slot is free)
			static const int one[] = { 1 };
			// (not at the first merchant when others are named: the first is known for its food)
			for (int slot = 0, pick; (prefer.size() < 2 || rank(mer) > 0) && bought < 14 && !g_leave && (pick = PickOffer(offers, worn, (int)std::min(purse, 1000000L), slot, LivesByWeapon(townClass))) >= 0;)
			{
				if (buy(offers[pick].shopSlot, offers[pick].item, "gear", one, 1))
				{
					if (slot == 13) power = offers[pick].power;
					worn.insert(slot);
					bought++;
				}
				else
					purse = std::min(purse, (long)offers[pick].cost - 1);	// we had less than we thought
				offers.erase(offers.begin() + pick);
			}
			// and a better weapon than the one in hand: it goes to a pack, the next session puts it on
			int better = worn.count(13) && power > 0 && !g_leave ? PickUpgrade(offers, power, (int)std::min(purse, 1000000L)) : -1;
			if (better >= 0 && buy(offers[better].shopSlot, offers[better].item, "weapon", one, 1))
			{
				BotLog(charname, st.zone, "action=NewWeapon item=%d power=%.0f>%.0f", offers[better].item, power, offers[better].power);
				power = offers[better].power;
				bought++;
			}
			// and the spells of our level: a third of the purse at most for one
			for (size_t k = 0; k < scrolls.size() && !g_leave; k++)
			{
				int cost = (int)(scrolls[k].first.cost * asks + 1), spell = scrolls[k].second;
				if (cost > purse / 3 || !WantsScroll(townClass, townLevel, book, spell) || !buy(scrolls[k].first.shopSlot, scrolls[k].first.item, "spell", one, 1))
					continue;
				BotLog(charname, st.zone, "action=NewSpell spell=%s", FindSpell(townClass, spell)->name);
				book.insert(spell);
				bought++;
			}
			z->Send(0x3720, 0, 0);	// OP_ShopEnd: close the window
			{ std::vector<Packet*> g = Collect(*z, 600, [](const std::vector<Packet*>&) { return false; }); DeleteAll(g); }
		}
		BotLog(charname, st.zone, "action=Town town=%s merchants=%d sold=%d food=%d drink=%d gear=%d worn=%d>%d purse=%ld>%ld", town.c_str(), visited, sold, haveFood ? 1 : 0, haveDrink ? 1 : 0,
		       bought, wornBefore, (int)worn.size(), purseBefore, purse);
		// back: a new session, so that it starts from where we stand (the legs walk from the profile's position)
		z->Disconnect();
		delete z;
		z = new EqSession();
		st = ZoneState();
		in = false;
		for (int attempt = 0; attempt < 8 && !in && !g_leave; attempt++)
		{
			long until = NowMs() + 15000;
			while (NowMs() < until && !g_leave) { struct timeval tv = { 0, 200000 }; select(0, 0, 0, 0, &tv); }
			if (g_leave)
				break;	// asked to leave: the next login starts here, in town (world.py walks it back)
			if (attempt) { delete z; z = new EqSession(); st = ZoneState(); }
			in = EnterZone(host, user, pass, charname, *z, st);
		}
		bool ok = in && TravelLegs(host, user, pass, charname, z, st, back, lines) == (int)back.size();
		BotLog(charname, st.zone, "action=TownBack result=%s zone=%s", ok ? "ok" : g_leave ? "leaving" : "failed", st.zone.empty() ? town.c_str() : st.zone.c_str());
		if (in) z->Disconnect();
		delete z;
		return ok;
	}

	void Usage()
	{
		fprintf(stderr, "usage: eqbot login  <login-host> <user> <password> [port=5999]\n"
		                "       eqbot create <login-host> <user> <password> <character>\n"
		                "       eqbot play   <login-host> <user> <password> <character>\n"
		                "       eqbot test   <login-host> <user> <password> <character>\n"
		                "       eqbot wield  <login-host> <user> <password> <character>\n"
		                "       eqbot effects <login-host> <user> <password> <character>\n"
		                "       eqbot chat   <login-host> <user> <password> <character> [lines=300]\n"
		                "       eqbot group  <login-host> <password> <user:character> <user:character> <user:character>\n"
		                "       eqbot walk   <login-host> <user> <password> <character> <waypoints file> [seconds=60]\n"
		                "       eqbot hunt   <login-host> <user> <password> <character> [seconds=300]\n"
		                "       eqbot cast   <login-host> <user> <password> <character> <gem> <spell id>\n"
		                "       eqbot tell   <login-host> <user> <password> <character> <to> <text> [seconds=10]\n"
		                "       eqbot travel <login-host> <user> <password> <character> <zone,zone,...> [zonelines.tsv]\n");
	}
}

int main(int argc, char** argv)
{
	if (argc >= 5 && std::string(argv[1]) == "login")
		return Login(argv[2], argc > 5 ? atoi(argv[5]) : 5999, argv[3], argv[4]);
	if (argc >= 6 && std::string(argv[1]) == "create")
		return Create(argv[2], argv[3], argv[4], argv[5]);
	if (argc >= 6 && std::string(argv[1]) == "play")
		return Play(argv[2], argv[3], argv[4], argv[5]);
	if (argc >= 6 && std::string(argv[1]) == "test")
		return Test(argv[2], argv[3], argv[4], argv[5]);
	if (argc >= 6 && std::string(argv[1]) == "wield")
		return Wield(argv[2], argv[3], argv[4], argv[5]);
	if (argc >= 6 && std::string(argv[1]) == "effects")
		return Effects(argv[2], argv[3], argv[4], argv[5]);
	if (argc >= 7 && std::string(argv[1]) == "group")
		return GroupTest(argv[2], argv[3], argv[4], argv[5], argv[6]);
	if (argc >= 6 && std::string(argv[1]) == "chat")
		return Chat(argv[2], argv[3], argv[4], argv[5], argc > 6 ? atoi(argv[6]) : 300);
	if (argc >= 7 && std::string(argv[1]) == "travel")
		return Travel(argv[2], argv[3], argv[4], argv[5], argv[6], argc > 7 ? argv[7] : "../botd/paths/zonelines.tsv");
	if (argc >= 8 && std::string(argv[1]) == "tell")
		return Tell(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], argc > 8 ? atoi(argv[8]) : 10);
	if (argc >= 8 && std::string(argv[1]) == "cast")
		return Cast(argv[2], argv[3], argv[4], argv[5], atoi(argv[6]), atoi(argv[7]));
	if (argc >= 6 && std::string(argv[1]) == "hunt")
		return Hunt(argv[2], argv[3], argv[4], argv[5], argc > 6 ? atoi(argv[6]) : 300);
	if (argc >= 7 && std::string(argv[1]) == "walk")
		return Walk(argv[2], argv[3], argv[4], argv[5], argv[6], argc > 7 ? atoi(argv[7]) : 60);
	Usage();
	return 2;
}
