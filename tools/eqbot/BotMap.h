// The zone's collision map (Maps/<zone>.map, the file the zone server reads: Zone/Include/map.h), for a
// bot to stay on the ground and not walk through what stands on it. Only the triangles are used; the
// file's own quadtree is skipped for a plain grid.
#ifndef BOTMAP_H
#define BOTMAP_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <algorithm>
#include <functional>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

class BotMap
{
public:
	static const int kNoGround = -999999;

	bool Load(const std::string& file)
	{
		FILE* f = fopen(file.c_str(), "rb");
		if (!f)
			return false;
		unsigned char head[14];	// uint32 version, uint32 faces, uint16 nodes, uint32 face lists
		uint32_t version = 0, count = 0;
		bool ok = fread(head, sizeof(head), 1, f) == 1;
		if (ok)
		{
			memcpy(&version, head, 4);
			memcpy(&count, head + 4, 4);
			ok = version == 0x01000000 && count > 0 && count < 4000000;
		}
		if (ok)
		{
			faces.resize(count);	// 13 floats each: three corners, then the plane
			ok = fread(&faces[0], sizeof(Face), count, f) == count;
		}
		fclose(f);
		if (!ok)
		{
			faces.clear();
			return false;
		}
		covered = false;
		minX = minY = 1e9f; float maxX = -1e9f, maxY = -1e9f;
		for (size_t i = 0; i < faces.size(); i++)
		{
			const Face& t = faces[i];
			minX = std::min(minX, std::min(t.ax, std::min(t.bx, t.cx))); maxX = std::max(maxX, std::max(t.ax, std::max(t.bx, t.cx)));
			minY = std::min(minY, std::min(t.ay, std::min(t.by, t.cy))); maxY = std::max(maxY, std::max(t.ay, std::max(t.by, t.cy)));
		}
		cols = (int)((maxX - minX) / kCell) + 1;
		rows = (int)((maxY - minY) / kCell) + 1;
		cells.assign((size_t)cols * rows, std::vector<uint32_t>());
		for (size_t i = 0; i < faces.size(); i++)
		{
			const Face& t = faces[i];
			int c0 = Col(std::min(t.ax, std::min(t.bx, t.cx))), c1 = Col(std::max(t.ax, std::max(t.bx, t.cx)));
			int r0 = Row(std::min(t.ay, std::min(t.by, t.cy))), r1 = Row(std::max(t.ay, std::max(t.by, t.cy)));
			for (int r = r0; r <= r1; r++)
				for (int c = c0; c <= c1; c++)
					cells[(size_t)r * cols + c].push_back((uint32_t)i);
		}
		int floors = 0, under = 0;
		for (size_t i = 0; i < faces.size(); i += std::max((size_t)1, faces.size() / 800))
		{
			const Face& t = faces[i];
			float nx = (t.by - t.ay) * (t.cz - t.az) - (t.bz - t.az) * (t.cy - t.ay), ny = (t.bz - t.az) * (t.cx - t.ax) - (t.bx - t.ax) * (t.cz - t.az);
			float nz = (t.bx - t.ax) * (t.cy - t.ay) - (t.by - t.ay) * (t.cx - t.ax), len = sqrtf(nx * nx + ny * ny + nz * nz);
			if (len < 1 || fabsf(nz) / len < 0.8f)
				continue;	// a wall, a steep slope
			float x = (t.ax + t.bx + t.cx) / 3, y = (t.ay + t.by + t.cy) / 3, z = (t.az + t.bz + t.cz) / 3;
			floors++;
			under += Blocked(x, y, z + 3, x, y, z + 400);
		}
		covered = under * 100 > floors * 45;
		return true;
	}

	bool Loaded() const { return !faces.empty(); }

	// A dungeon or a city: about half its floors or more have something over them (dungeons and cities
	// 52 to 81 %, open zones 10 to 36 %). Its doors want a finer path grid.
	bool Covered() const { return covered; }

	// The feet of someone at z, `above` units over the ground: the surface right under, unless there is
	// none near (a hole in the map, water the map lacks): then z - above as it is.
	float Feet(float x, float y, float z, float above) const
	{
		float g = Ground(x, y, z + 2);
		return g == kNoGround || g < z - above - kMaxDrop ? z - above : g;
	}

	// The highest surface under (x, y) that is not above `from`: kNoGround when there is none. In a
	// covered zone only what faces up counts (true of its floors, false of its ceilings); an open zone's
	// map has ground turned either way.
	float Ground(float x, float y, float from) const
	{
		float best = kNoGround;
		if (!Inside(x, y))
			return best;
		const std::vector<uint32_t>& in = cells[(size_t)Row(y) * cols + Col(x)];
		for (size_t i = 0; i < in.size(); i++)
		{
			const Face& t = faces[in[i]];
			float d = (t.by - t.cy) * (t.ax - t.cx) + (t.cx - t.bx) * (t.ay - t.cy);
			if (fabsf(d) < 1e-6f)
				continue;	// seen edge on
			if (covered && d < 0)
				continue;	// a ceiling (it faces down): on it one walks between two floors of a dungeon
			float u = ((t.by - t.cy) * (x - t.cx) + (t.cx - t.bx) * (y - t.cy)) / d;
			float v = ((t.cy - t.ay) * (x - t.cx) + (t.ax - t.cx) * (y - t.cy)) / d;
			if (u < 0 || v < 0 || u + v > 1)
				continue;
			float z = u * t.az + v * t.bz + (1 - u - v) * t.cz;
			if (z <= from && z > best)
				best = z;
		}
		return best;
	}

	// Does the segment a-b cross a triangle?
	bool Blocked(float ax, float ay, float az, float bx, float by, float bz) const
	{
		if (!Inside(ax, ay) || !Inside(bx, by))
			return false;
		int c0 = Col(std::min(ax, bx)), c1 = Col(std::max(ax, bx)), r0 = Row(std::min(ay, by)), r1 = Row(std::max(ay, by));
		for (int r = r0; r <= r1; r++)
			for (int c = c0; c <= c1; c++)
			{
				const std::vector<uint32_t>& in = cells[(size_t)r * cols + c];
				for (size_t i = 0; i < in.size(); i++)
					if (Crosses(faces[in[i]], ax, ay, az, bx, by, bz))
						return true;
			}
		return false;
	}

	// Zone lines to keep out of (squares: centre and half side): no step enters one, those inside may leave.
	struct Line { float x, y, r; };
	std::vector<Line> lines;
	bool InLine(float x, float y) const
	{
		for (size_t i = 0; i < lines.size(); i++)
			if (fabsf(x - lines[i].x) <= lines[i].r && fabsf(y - lines[i].y) <= lines[i].r)
				return true;
		return false;
	}

	// One step from (x, y), feet at z, to (nx, ny): the feet's height there, kNoGround when it cannot be
	// taken. The highest surface within reach first, then the one under it (the way through a low arch
	// goes under it, not onto it).
	float StepTo(float x, float y, float z, float nx, float ny, float stepUp, float eye) const
	{
		if (!lines.empty() && InLine(nx, ny) && !InLine(x, y))
			return kNoGround;
		float from = z + stepUp;
		for (int t = 0; t < 2; t++)
		{
			float g = Ground(nx, ny, from);
			if (g == kNoGround || g < z - kMaxDrop)
				break;
			if (!Blocked(x, y, z + eye, nx, ny, g + eye))
				return g;
			from = g - 1;
		}
		return kNoGround;
	}

	// Can a walker go straight from a (feet at az) to b: ground all along, never higher than stepUp above
	// the last, nothing crossed at eye height above the feet? Gives the feet's height at b.
	bool Walkable(float ax, float ay, float az, float bx, float by, float stepUp, float eye, float& bz) const
	{
		float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
		int n = (int)(len / kGrid) + 1;
		float x = ax, y = ay, z = az;
		for (int i = 1; i <= n; i++)
		{
			float nx = ax + dx * i / n, ny = ay + dy * i / n, g = StepTo(x, y, z, nx, ny, stepUp, eye);
			if (g == kNoGround)
				return false;
			x = nx; y = ny; z = g;
		}
		bz = z;
		return true;
	}

	// The feet's heights along such a walk, at its start and at each of its steps (the last one again where it stops).
	std::vector<float> Heights(float ax, float ay, float az, float bx, float by, float stepUp, float eye) const
	{
		float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
		int n = (int)(len / kGrid) + 1;
		std::vector<float> h(1, az);
		float x = ax, y = ay;
		for (int i = 1; i <= n; i++)
		{
			float nx = ax + dx * i / n, ny = ay + dy * i / n, g = StepTo(x, y, h.back(), nx, ny, stepUp, eye);
			h.push_back(g == kNoGround ? h.back() : g);
			x = nx; y = ny;
		}
		return h;
	}

	// A way round what stands between a and b (A* from a's feet, on a grid of `grid` units laid on the zone,
	// not on a: laid on a, a narrow door was found or not depending on where a stood): the points to go
	// through, b last, with straight runs merged. bz: the goal's feet (what lies right above or under it is
	// not it), kNoGround when unknown. A cell counts once per floor: a dungeon's lie over each other.
	// Empty when none turned up within `budget` cells.
	std::vector<std::pair<float, float> > Path(float ax, float ay, float az, float bx, float by, float bz, float stepUp, float eye, int budget, int grid) const
	{
		struct Node { float g, f, x, y, z; int parent; int i, j; };
		std::vector<Node> nodes;
		std::unordered_map<long, int> seen;	// cell and floor -> node
		// the cheapest first; a node reached again by a shorter way is put in twice, the dearer entry skipped
		std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int> >, std::greater<std::pair<float, int> > > open;	// f, node
		std::vector<std::pair<float, float> > out;
		if (!Loaded())
			return out;
		const float goal = grid * 1.5f;
		nodes.push_back(Node{ 0, Dist(ax, ay, bx, by), ax, ay, az, -1, (int)floorf(ax / grid + 0.5f), (int)floorf(ay / grid + 0.5f) });
		open.push(std::make_pair(nodes[0].f, 0));	// where a stands is no cell: its own cell is a neighbour
		int found = -1;
		while (!open.empty() && (int)nodes.size() < budget)
		{
			int cur = open.top().second;
			bool stale = open.top().first > nodes[cur].f;
			open.pop();
			if (stale)
				continue;
			Node c = nodes[cur];
			if (Dist(c.x, c.y, bx, by) <= goal)
			{
				float z;
				if (Walkable(c.x, c.y, c.z, bx, by, stepUp, eye, z) && (bz == kNoGround || fabsf(z - bz) < kFloor)) { found = cur; break; }
			}
			for (int d = cur ? 1 : 0; d < 9; d++)
			{
				static const int di[] = { 0, 1, 1, 0, -1, -1, -1, 0, 1 }, dj[] = { 0, 0, 1, 1, 1, 0, -1, -1, -1 };
				int ni = c.i + di[d], nj = c.j + dj[d];
				float nx = (float)ni * grid, ny = (float)nj * grid, dist = c.g + Dist(c.x, c.y, nx, ny);
				float g = StepTo(c.x, c.y, c.z, nx, ny, stepUp, eye);
				if (g == kNoGround)
					continue;
				long key = Key(ni, nj, g);
				std::unordered_map<long, int>::iterator s = seen.find(key);
				if (s != seen.end() && nodes[s->second].g <= dist)
					continue;
				Node n = { dist, dist + Dist(nx, ny, bx, by), nx, ny, g, cur, ni, nj };
				if (s != seen.end())
				{
					nodes[s->second] = n;
					open.push(std::make_pair(n.f, s->second));
				}
				else
				{
					seen[key] = (int)nodes.size();
					nodes.push_back(n);
					open.push(std::make_pair(n.f, (int)nodes.size() - 1));
				}
			}
		}
		if (found < 0)
			return out;
		std::vector<int> chain;
		for (int k = found; k >= 0; k = nodes[k].parent)
			chain.push_back(k);
		std::reverse(chain.begin(), chain.end());
		// from each point, the farthest one further on that a straight walk reaches, on the very surface the search
		// was on (else the next cell): a few units lower, on a ledge under it, what follows is out of reach
		float x = ax, y = ay, z = az;
		for (size_t at = 0; at + 1 < chain.size(); )
		{
			size_t next = at + 1;
			float nz = nodes[chain[next]].z;
			for (size_t k = chain.size() - 1; k > at + 1; k--)
			{
				const Node& to = nodes[chain[k]];
				float pz;
				if (Walkable(x, y, z, to.x, to.y, stepUp, eye, pz) && fabsf(pz - to.z) < 1) { next = k; nz = to.z; break; }
			}
			at = next;
			x = nodes[chain[at]].x; y = nodes[chain[at]].y; z = nz;
			out.push_back(std::make_pair(x, y));
		}
		out.push_back(std::make_pair(bx, by));
		return out;
	}

	static const int kGrid = 8;	// the path grid: narrower than the gaps between trunks
	static const int kFineGrid = 4;	// the one of a covered zone: some doors are 6 wide
	// A drop no walker takes: through a hole in the map it would land on the zone's boundary floor,
	// 60 units under Innothule's swamp, and walk on under the world
	static const int kMaxDrop = 30;
	static const int kFloor = 12;	// two heights further apart than this are two floors

private:
	struct Face { float ax, ay, az, bx, by, bz, cx, cy, cz, nx, ny, nz, nd; };

	static long Key(int i, int j, float z) { return ((long)i * 100003L + j) * 1000 + (long)floorf(z / kFloor); }
public:
	static float Dist(float ax, float ay, float bx, float by) { return sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay)); }
private:

	static const int kCell = 32;
	std::vector<Face> faces;
	std::vector<std::vector<uint32_t> > cells;
	float minX, minY;
	int cols, rows;
	bool covered = false;

	int Col(float x) const { int c = (int)((x - minX) / kCell); return c < 0 ? 0 : c >= cols ? cols - 1 : c; }
	int Row(float y) const { int r = (int)((y - minY) / kCell); return r < 0 ? 0 : r >= rows ? rows - 1 : r; }
	bool Inside(float x, float y) const { return Loaded() && x >= minX && y >= minY && x < minX + cols * kCell && y < minY + rows * kCell; }

	// Moller-Trumbore, on the segment only.
	static bool Crosses(const Face& t, float ax, float ay, float az, float bx, float by, float bz)
	{
		float dx = bx - ax, dy = by - ay, dz = bz - az;
		float e1x = t.bx - t.ax, e1y = t.by - t.ay, e1z = t.bz - t.az, e2x = t.cx - t.ax, e2y = t.cy - t.ay, e2z = t.cz - t.az;
		float px = dy * e2z - dz * e2y, py = dz * e2x - dx * e2z, pz = dx * e2y - dy * e2x;
		float det = e1x * px + e1y * py + e1z * pz;
		if (fabsf(det) < 1e-6f)
			return false;
		float sx = ax - t.ax, sy = ay - t.ay, sz = az - t.az;
		float u = (sx * px + sy * py + sz * pz) / det;
		if (u < 0 || u > 1)
			return false;
		float qx = sy * e1z - sz * e1y, qy = sz * e1x - sx * e1z, qz = sx * e1y - sy * e1x;
		float v = (dx * qx + dy * qy + dz * qz) / det;
		if (v < 0 || u + v > 1)
			return false;
		float k = (e2x * qx + e2y * qy + e2z * qz) / det;
		return k >= 0 && k <= 1;
	}
};

// A walker's steering on a BotMap: straight at the goal; if something is in the way, the smallest free turn,
// on the side taken a moment ago (else it sways left and right before a wall); turned aside or shut in, a
// way round (BotMap::Path) followed point by point. Shut in with no way round, it walks through, or, with
// `solid`, stays there and says so.
class BotWalker
{
public:
	struct Step
	{
		bool moved, through;	// a step was taken; it went through something
		int turn;				// degrees turned aside (0: straight)
		bool newDetour;			// that turn starts a detour (none in the last 2 s)
		int search;				// a path was looked for: 1 found, -1 none
		int points; long ms;	// the path's points, the search's time
		float headX, headY;		// where to face
		bool stuck;				// solid: no way there
	};
	bool paths;	// look for paths (else turns only)
	bool solid;	// never through a wall

	BotWalker() : paths(true), solid(false), side(1), sideUntil(0), at(0), aside(0), searchAfter(0), straightUntil(0), failX(0), failY(0) {}

	void Reset() { path.clear(); aside = 0; straightUntil = 0; }

	// Up to s units from (x, y), feet at `feet`, toward (tx, ty), at `now` (ms); x, y and feet move.
	// tz: the goal's feet, for a zone with floors over each other (kNoGround: any).
	Step Walk(const BotMap& map, float& x, float& y, float& feet, float tx, float ty, float s, long now, float tz = BotMap::kNoGround)
	{
		Step r = { false, false, 0, false, 0, 0, 0, tx, ty, false };
		goalFeet = tz;
		// what the last failed search said holds for its goal only
		if (now < straightUntil && (fabsf(tx - failX) >= 20 || fabsf(ty - failY) >= 20))
		{
			straightUntil = 0;
			searchAfter = std::min(searchAfter, searchedAt + 3000);
		}
		s = std::min(s, BotMap::Dist(x, y, tx, ty));	// never past the goal
		// a path made for somewhere else (the target moved on): dropped
		if (!path.empty() && (fabsf(forX - tx) > (leg ? 200 : 20) || fabsf(forY - ty) > (leg ? 200 : 20)))
			path.clear();
		// the next point of the path, walked right onto: the way on from it is clear from there, not from a
		// step aside (passing a step short of the points walked into the corners they go round)
		float ax = tx, ay = ty;
		while (!path.empty() && at + 1 < path.size() && BotMap::Dist(x, y, path[at].first, path[at].second) < 0.5f)
		{
			legX = path[at].first; legY = path[at].second;
			at++;
		}
		// the end of a leg: the next one
		if (!path.empty() && leg && at + 1 >= path.size() && BotMap::Dist(x, y, path[at].first, path[at].second) < 0.5f)
		{
			path.clear();
			Search(map, x, y, feet, tx, ty, now, r);
		}
		if (!path.empty() && (leg || at + 1 < path.size()))
		{
			ax = path[at].first; ay = path[at].second;
			s = std::min(s, BotMap::Dist(x, y, ax, ay));
		}
		// at the end of the path, a floor too low: we fell on the way; from here, another path or none
		if (solid && !path.empty() && goalFeet != BotMap::kNoGround && fabsf(goalFeet - feet) >= BotMap::kFloor && BotMap::Dist(x, y, tx, ty) < 1)
			path.clear();
		// a goal on another floor: straight at it leads under it or over it
		if (solid && path.empty() && goalFeet != BotMap::kNoGround && fabsf(goalFeet - feet) >= BotMap::kFloor && now >= searchAfter)
		{
			r.stuck = !Search(map, x, y, feet, tx, ty, now, r);
			return r;
		}
		// turning aside for 3 s while on a path: it no longer fits (something moved us): a new one
		if (!path.empty() && aside > 12 && now >= searchAfter)
		{
			aside = 0;
			if (Search(map, x, y, feet, tx, ty, now, r))
				return r;
		}
		static const float kTurn[] = { 0, 30, 60, 90, 120 };
		float base = atan2f(ay - y, ax - x);
		int first = now < sideUntil ? side : 1;
		// no path led there a moment ago: straight at it (through what is in the way) rather than turning
		// round and round, as before the paths (a zone line beyond a gap in the map, a goal inside a wall)
		int turns = now < straightUntil ? 1 : 5;
		for (int k = 0; k < turns; k++)
			for (int t = 0; t < (k ? 2 : 1); t++)
			{
				int sd = t ? -first : first;
				float a = base + sd * kTurn[k] * 3.14159265f / 180;
				float nx = x + cosf(a) * s, ny = y + sinf(a) * s;
				// in a dungeon, on a path: the height the search found there. Asking the map again at each step, longer than
				// the search's, led under a steep ramp or off the edge of a ledge, a floor too low: a group of four
				// ended in a pocket under a ramp of Blackburrow, with no way out
				float g = k == 0 && solid && !leg && OnLeg(x, y) ? PathHeight(map, nx, ny) : map.StepTo(x, y, feet, nx, ny, kStepUp, kEye);
				if (g == BotMap::kNoGround && k == 0 && OnLeg(x, y) && (solid || !map.InLine(nx, ny)))
				{
					// on a leg the search walked all along, from other spots than ours: over rubble under a low
					// ceiling the one between is refused. Turning aside there is how a bot got shut in (or, by a
					// tree in the open, went to and fro until its journey timed out).
					g = map.Ground(nx, ny, feet + kStepUp);
					if (g == BotMap::kNoGround || g < feet - BotMap::kMaxDrop)
						g = feet;
				}
				if (g == BotMap::kNoGround)
					continue;
				if (k > 0)
				{
					r.turn = (int)(sd * kTurn[k]);
					r.newDetour = now >= sideUntil;
					side = sd; sideUntil = now + 2000;
					// turning aside without a path: look for one (a turn alone walks into dead ends)
					if (path.empty() && now >= searchAfter && Search(map, x, y, feet, tx, ty, now, r))
						return r;
				}
				aside = k > 0 ? aside + 1 : 0;
				x = nx; y = ny; feet = g;
				r.moved = true;
				r.headX = x + cosf(a) * 10; r.headY = y + sinf(a) * 10;
				return r;
			}
		// shut in on all sides: a path from here, else through
		if (now >= searchAfter && Search(map, x, y, feet, tx, ty, now, r))
			return r;
		// in solid ground already (no floor under us): the only way out is through
		if (solid && map.Ground(x, y, feet + kStepUp) != BotMap::kNoGround)
		{
			r.stuck = now < straightUntil;	// a search failed; else the next one will tell
			return r;
		}
		float d = BotMap::Dist(x, y, tx, ty);
		if (d > 0.01f) { x += (tx - x) / d * s; y += (ty - y) / d * s; }
		float g = map.Ground(x, y, feet + 50);
		if (g != BotMap::kNoGround && g >= feet - BotMap::kMaxDrop) feet = g;
		r.moved = r.through = true;
		return r;
	}

	static const int kStepUp = 8;	// what we step up without a jump
	static const int kEye = 4;		// the height above the feet that must be free

private:
	std::vector<std::pair<float, float> > path;
	std::vector<std::vector<float> > heights;	// of each leg of the path, from its start on (solid)
	float legX = 0, legY = 0;	// where the leg to path[at] starts
	float forX = 0, forY = 0;	// the goal the path is for
	bool leg = false;	// it leads only some of the way there

	// Still on the straight line of the path's current leg (nothing pushed us off)?
	bool OnLeg(float x, float y) const
	{
		if (path.empty() || at >= path.size())
			return false;
		float dx = path[at].first - legX, dy = path[at].second - legY, len = sqrtf(dx * dx + dy * dy);
		if (len < 0.01f)
			return false;
		float along = ((x - legX) * dx + (y - legY) * dy) / len, off = fabsf((x - legX) * dy - (y - legY) * dx) / len;
		return off < 1.0f && along > -1 && along < len + 1;
	}

	// The feet at a place of the path's current leg: the surface close to where the search walked there.
	float PathHeight(const BotMap& map, float x, float y) const
	{
		if (at >= heights.size() || heights[at].size() < 2)
			return BotMap::kNoGround;
		const std::vector<float>& h = heights[at];
		float len = BotMap::Dist(legX, legY, path[at].first, path[at].second);
		float f = len < 0.01f ? 1 : std::min(1.0f, BotMap::Dist(legX, legY, x, y) / len);
		f *= h.size() - 1;
		size_t i = std::min((size_t)f, h.size() - 2);
		float z = h[i] + (h[i + 1] - h[i]) * (f - i);
		float g = map.Ground(x, y, std::max(h[i], h[i + 1]) + 1);
		return g == BotMap::kNoGround || g < std::min(h[i], h[i + 1]) - 1 ? z : g;
	}

	int side; long sideUntil;
	size_t at;
	int aside;	// steps in a row turned aside
	long searchAfter, straightUntil, searchedAt = 0;
	float failX, failY;	// the last place no path led to
	float goalFeet = BotMap::kNoGround;

	bool Search(const BotMap& map, float x, float y, float feet, float tx, float ty, long now, Step& r)
	{
		searchedAt = now;
		searchAfter = now + 3000;	// at most one search every 3 s: each costs up to ~70 ms (~200 far away)
		float d = BotMap::Dist(x, y, tx, ty);
		if (!paths)
			return false;
		clock_t c0 = clock();
		// too far for one search: a leg of the way, straight towards the goal or some way aside (a bot back from Grobb,
		// its camp 4300 units north, walked into the side of the zone line's tunnel until its session ended)
		if (d > kFar && !map.Covered())
		{
			static const int kAside[] = { 0, 30, -30, 60, -60 };
			path.clear();
			for (int k = 0; k < 5 && path.empty(); k++)
			{
				float a = atan2f(ty - y, tx - x) + kAside[k] * 3.14159265f / 180;
				path = map.Path(x, y, feet, x + cosf(a) * kLeg, y + sinf(a) * kLeg, BotMap::kNoGround, kStepUp, kEye, 12000, BotMap::kGrid);
			}
			return Found(map, x, y, feet, tx, ty, now, c0, r, true);
		}
		if (d > 3000)
			return false;
		// A* heads for the goal: across open ground a far one costs little more, a maze much more
		path = map.Covered() ? map.Path(x, y, feet, tx, ty, goalFeet, kStepUp, kEye, 30000, BotMap::kFineGrid)
			: map.Path(x, y, feet, tx, ty, goalFeet, kStepUp, kEye, d > 600 ? 25000 : 8000, BotMap::kGrid);
		return Found(map, x, y, feet, tx, ty, now, c0, r);
	}

	static const int kFar = 1500, kLeg = 600;

	// A search is over: its path is ours, or that place is left alone for a while.
	bool Found(const BotMap& map, float x, float y, float feet, float tx, float ty, long now, clock_t c0, Step& r, bool partly = false)
	{
		at = 0;
		forX = tx; forY = ty;
		leg = partly;
		legX = x; legY = y;
		r.ms = (long)((clock() - c0) * 1000 / CLOCKS_PER_SEC);
		r.points = (int)path.size();
		r.search = path.empty() ? -1 : 1;
		if (path.empty())
		{
			// up a slope too steep, or inside something: not again for that place before 20 s
			if (fabsf(tx - failX) < 20 && fabsf(ty - failY) < 20)
				searchAfter = now + 20000;
			failX = tx; failY = ty;
			straightUntil = now + 20000;
		}
		heights.clear();
		if (solid)
		{
			float px = x, py = y, h = feet;
			for (size_t i = 0; i < path.size(); i++)
			{
				heights.push_back(map.Heights(px, py, h, path[i].first, path[i].second, kStepUp, kEye));
				h = heights.back().back(); px = path[i].first; py = path[i].second;
			}
		}
		return !path.empty();
	}
};

#endif
