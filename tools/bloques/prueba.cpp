// Forja SX2, 419 in the app: the recompilers' block list in pieces and its jumps (pcsx2/x86/BaseblockEx.h) against the ones they replaced (one
// array and a std::multimap), with random inserts, removals and searches. On the PC, in WSL:
//   clang++ -std=c++20 -O2 -I. -Itools/bloques/falsos tools/bloques/prueba.cpp -o /tmp/bloques && /tmp/bloques
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <vector>
#include "pcsx2/x86/BaseblockEx.h"
#include "pcsx2/x86/BaseblockEx.cpp"

struct Old
{
	std::vector<BASEBLOCKEX> b;
	std::multimap<u32, uptr> links;
	int last(u32 pc) const
	{
		if (b.empty())
			return -1;
		int lo = 0, hi = (int)b.size() - 1;
		while (lo != hi)
		{
			const int mid = (lo + hi + 1) >> 1;
			if (b[mid].startpc > pc)
				hi = mid - 1;
			else
				lo = mid;
		}
		return lo;
	}
	void insert(u32 pc, uptr fn)
	{
		size_t i = 0, n = b.size();
		while (i < n)
		{
			const size_t mid = (i + n) >> 1;
			if (b[mid].startpc > pc)
				n = mid;
			else
				i = mid + 1;
		}
		BASEBLOCKEX x{};
		x.startpc = pc;
		x.fnptr = fn;
		b.insert(b.begin() + i, x);
	}
};

#define CHECK(c) do { if (!(c)) { std::printf("MAL: %s, linea %d\n", #c, __LINE__); std::exit(1); } } while (0)

int main()
{
	std::mt19937 rng(7);
	static std::vector<u32> code(1 << 22);
	u64 checks = 0;
	for (int round = 0; round < 24; round++)
	{
		BaseBlocks now;
		Old old;
		const uptr rec = (uptr)&code[0];
		now.SetJITCompile((void*)rec);
		std::set<u32> have;
		u32 longest = 0;
		const u32 span = round % 3 == 0 ? 4000 : round % 3 == 1 ? 60000 : 2000000;
		const int ops = round < 12 ? 6000 : 60000;
		size_t jump = 1;
		for (int op = 0; op < ops; op++)
		{
			const u32 pc = (rng() % span) * 4, what = rng() % 100;
			if (what < 62)
			{
				if (!have.insert(pc).second)
					continue;
				const uptr fn = (uptr)&code[rng() % code.size()];
				for (auto [i, e] = old.links.equal_range(pc); i != e; ++i)
					CHECK(true);
				BASEBLOCKEX* p = now.New(pc, fn);
				old.insert(pc, fn);
				const u32 size = rng() % 60 == 0 ? 200 + rng() % 900 : 1 + rng() % 40; // a long one now and then, with shorter ones inside
				longest = std::max(longest, size * 4);
				p->size = size;
				old.b[old.last(pc)].size = size;
				for (auto [i, e] = old.links.equal_range(pc); i != e; ++i)
					CHECK(*(u32*)i->second == (u32)(fn - (i->second + 4)));
			}
			else if (what < 80 && jump < code.size())
			{
				s32* at = (s32*)&code[jump++];
				now.Link(pc, at);
				old.links.emplace(pc, (uptr)at);
				const int i = old.last(pc);
				const bool there = i >= 0 && old.b[i].startpc == pc;
				CHECK((uptr)*(u32*)at == (uptr)(u32)((there ? old.b[i].fnptr : rec) - ((uptr)at + 4)));
			}
			else if (what < 84 && !old.b.empty())
			{
				const int a = rng() % old.b.size(), b = std::min<int>(old.b.size() - 1, a + (rng() % 50 == 0 ? rng() % 1500 : rng() % 6));
				std::vector<u32> gone;
				for (int k = a; k <= b; k++)
				{
					gone.push_back(old.b[k].startpc);
					have.erase(old.b[k].startpc);
				}
				now.Remove(a, b);
				old.b.erase(old.b.begin() + a, old.b.begin() + b + 1);
				for (u32 g : gone)
					for (auto [i, e] = old.links.equal_range(g); i != e; ++i)
						CHECK(*(u32*)i->second == (u32)(rec - (i->second + 4)));
			}
			else if (what < 90)
			{
				// recClear: every block with code in the range and no other, but one that must stay
				const u32 to = pc + (rng() % 30 == 0 ? 0x1000 : 4 * (1 + rng() % 8)), stays = rng() % 4 ? 0xffffffffu : pc;
				std::set<u32> gone, told;
				for (size_t k = 0; k < old.b.size();)
					if (old.b[k].startpc != stays && old.b[k].startpc < to && old.b[k].startpc + old.b[k].size * 4 > pc)
					{
						gone.insert(old.b[k].startpc);
						have.erase(old.b[k].startpc);
						old.b.erase(old.b.begin() + k);
					}
					else
						k++;
				const u32 n = now.RemoveOver(pc, to, longest, [&](u32 s) { return s == stays; }, [&](u32 s) { CHECK(told.insert(s).second); });
				CHECK(n == gone.size() && told == gone);
				for (u32 g : gone)
					for (auto [i, e] = old.links.equal_range(g); i != e; ++i)
						CHECK(*(u32*)i->second == (u32)(rec - (i->second + 4)));
			}
			else
			{
				CHECK(now.LastIndex(pc) == old.last(pc));
				const int i = old.last(pc);
				for (int k = i - 3; k <= i + 3; k++)
				{
					BASEBLOCKEX* p = now[k];
					const bool in = k >= 0 && k < (int)old.b.size();
					CHECK((p != nullptr) == in);
					if (in)
						CHECK(p->startpc == old.b[k].startpc && p->fnptr == old.b[k].fnptr && p->size == old.b[k].size);
				}
			}
			checks++;
		}
		for (size_t k = 0; k < old.b.size(); k++)
			CHECK(now[(int)k] && now[(int)k]->startpc == old.b[k].startpc && now[(int)k]->fnptr == old.b[k].fnptr && now[(int)k]->size == old.b[k].size);
		CHECK(!now[(int)old.b.size()]);
		now.Reset();
		CHECK(now.LastIndex(0) == -1 && !now[0]);
	}
	std::printf("BIEN: %llu operaciones iguales\n", (unsigned long long)checks);

	std::vector<u32> pcs(118000);
	for (u32 i = 0; i < pcs.size(); i++)
		pcs[i] = 0x100000 + i * 40;
	std::shuffle(pcs.begin(), pcs.end(), rng);
	const auto time = [&](auto f) { const auto t = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count() / pcs.size(); };
	Old o;
	BaseBlocks n;
	size_t j = 0;
	const double a = time([&] { for (u32 pc : pcs) { o.insert(pc, pc); o.links.emplace(pc ^ 64, pc); o.links.emplace(pc + 40, pc); } });
	const double b = time([&] { for (u32 pc : pcs) { n.New(pc, (uptr)&code[0]); n.Link(pc ^ 64, (s32*)&code[j++]); n.Link(pc + 40, (s32*)&code[j++]); } });
	volatile u32 sum = 0;
	const double c = time([&] { for (u32 pc : pcs) { int i = n.LastIndex(pc); for (int k = 0; k < 40; k++) if (BASEBLOCKEX* p = n[i--]) sum = sum + p->size; } });
	std::printf("mirar 40 bloques hacia atras: %.2f us\n", c);
	std::printf("118.000 bloques con dos saltos cada uno: antes %.2f us por bloque, ahora %.2f\n", a, b);
}
