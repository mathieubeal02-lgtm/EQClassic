# eqbot — headless Trilogy test client

A small Linux client that speaks the Trilogy protocol to the EQClassic servers, for smoke tests
and CI. It reuses the servers' own UDP layer (`Common/Source/EQPacket*.cpp`: sequencing, acks,
resends, fragments), since the wire format is the same in both directions.

```sh
cmake -S . -B build -DEQC_BUILD_SERVERS=OFF && cmake --build build --target eqbot   # needs libssl-dev
build/bin/eqbot login  <login-host> <user> <password> [port=5999]
build/bin/eqbot create <login-host> <user> <password> <character>
build/bin/eqbot play   <login-host> <user> <password> <character>
build/bin/eqbot test   <login-host> <user> <password> <character>   # GM account
build/bin/eqbot chat   <login-host> <user> <password> <character> [lines=300]   # each line said must come back as written
build/bin/eqbot group  <login-host> <password> <user:character> <user:character> <user:character>   # who joins a group leaves its own
build/bin/eqbot wield  <login-host> <user> <password> <character>   # GM account; dies with a weapon in hand, takes it back, hits
build/bin/eqbot effects <login-host> <user> <password> <character>  # GM account; a weapon's spell, a worn one, a second unique item refused
```
Without CMake, `tools/eqbot/build.sh` compiles it with g++ alone (needs libssl-dev and zlib1g-dev).

| Command | What it checks |
|---|---|
| `login` | Credentials (DES-encrypted like the client), session id, banner, server list, world status, session key |
| `create` | `login`, world character list, name approval, character creation. Does nothing if the character already exists. |
| `play` | `login`, world, enter world, then the zone handshake: player profile, zone header, spawns, "Enterzone complete". Ends with a clean disconnect. |
| `group` | Three players at once, three accounts. In one zone: the second joins the first, then the third without leaving; the first must hear that it is gone. With the first in another zone, in a group of two already (`character_.GID`): that group ends, and the third joins the second, which must not bring the first along. |
| `test` | `play`'s zone entry, then scenarios in the zone: the player profile decoded (a free general slot), the spawn list decoded, a GM command answering (`#loc`), `#si` putting an item on the cursor, putting it down and summoning again (the server used to keep a copy on the cursor), picking up an item of the ground when the zone has one, melee with a weapon (`EQBOT_WEAPON`, default the Fiery Avenger 11050, in the primary hand: the hits must come as slashes, not punches; the bot follows the NPC and faces it), and a quest NPC answering a hail (`EQBOT_HAIL=<npc name>`, default Brohan_Ironforge of North Qeynos; `-` skips it). With `EQBOT_DEATH=1` it ends by killing the character, healing it while dead and checking that the zone still answers. The character's account must be a GM (status 255). |

`legacy-test.sh [host] [user] [password] [character]` runs `test` (defaults 127.0.0.1, bot, bot, Qbottwo),
retrying while World still holds the previous session (Error 1018).

The output has one `[ OK ]`/`[FAIL]` line per step, and the exit code is 0 only when every step passed.
`EQBOT_VERBOSE=1` lists the zone packets and `EQBOT_RAW=1` dumps every datagram. `EQBOT_NETDEBUG=1`
prints the protocol layer's resends and drops and, when the zone goes silent, the headers of the last
6000 datagrams in and out (sequence, ack request, ack response): what found the sequence-wrap drop.

The creation payload (`charcreate_template.inc`) is a packet captured from the real client, a troll
shaman, with its name zeroed. The world server sets the starting items and zone itself.

`ci-e2e.sh <server dir> <eqbot>` is the end-to-end CI job (`.github/workflows/build.yml`, job
`e2e`). It runs MariaDB in Docker, imports the dump and patches, then runs the Release servers
under Wine. The bot then logs in, creates a character and plays twice. The second session catches
the zone failing to log the first one out, which shows up as "Error 1018: active character".

## Merchant check

`eqbot test` also buys from a merchant (step `merchant buy`): the closest merchant NPC, or the one whose
name starts with `EQBOT_SHOP_NPC`, sells `EQBOT_SHOP` (default 5; `-` skips) of its cheapest stack.
`merchant-test.sh` drives it twice against the legacy servers and reads the database: one copper short
of the price must be refused with the money left as it was, the exact price must buy the whole stack.
