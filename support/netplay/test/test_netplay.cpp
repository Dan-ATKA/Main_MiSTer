// test_netplay.cpp — x86 tests for the Main_MiSTer side of NES netplay (SPEC.md T3)
//
// Two Session engines talk over a simulated lossy network. Each drives a
// FakeFpga that follows the same mailbox protocol as rtl/netplay.sv, in
// simulated milliseconds. Build and run with `make` in this directory.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <vector>
#include <string>
#include <functional>

#include "../netplay_proto.h"
#include "../netplay_session.h"

using namespace netplay;

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKM(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 12345;
static uint32_t rnd() { rng_state = rng_state * 1103515245u + 12345u; return rng_state >> 8; }

// ---------------------------------------------------------------------------
// FakeFpga: rtl/netplay.sv at the mailbox level, plus a "game" whose state
// folds in every input it is given.

struct FakeFpga
{
	uint8_t mem[MB_SIZE] = {};
	Mailbox mb { mem };

	int      id;
	uint32_t frame_ms = 16;
	uint8_t  state = FS_IDLE, error = 0, sess = 0;
	uint32_t frame = 0;
	uint16_t stalls = 0;
	bool     have0 = false, have1 = false;
	uint8_t  a1 = 0, a2 = 0, b1 = 0, b2 = 0, cur1 = 0, cur2 = 0;
	uint64_t next_tick = 0;
	uint32_t game = 0x12345678;
	int      corrupt_crc_at = -1;
	bool     stalled = false;
	std::vector<std::pair<uint8_t, uint8_t>> seen;   // inputs per frame
	std::vector<uint8_t> posted;                     // LOCAL[] per frame
	std::function<uint8_t(uint64_t)> pad;

	explicit FakeFpga(int i) : id(i)
	{
		mb.wr(MB_MAGIC, MAGIC_VALUE);
		pad = [i](uint64_t now) { return (uint8_t)((now / (37 + 11 * i)) * (i ? 0x5B : 0x3D)); };
	}

	void status() { mb.wr(MB_STATUS, (uint64_t)frame << 32 | (uint64_t)state << 24 | (uint64_t)error << 16 | stalls); }

	bool fetch(uint32_t f, uint8_t *p1, uint8_t *p2)
	{
		uint64_t w = mb.rd(ring_off(MB_INPUT, f));
		uint32_t hi = (uint32_t)(w >> 32), lo = (uint32_t)w;
		uint32_t tag = (f & 0xFFFF) << 16 | (uint32_t)sess << 8;
		if ((hi & 0xFFFFFF00) != tag || (lo & 0xFFFFFF00) != tag) return false;
		*p1 = (uint8_t)lo; *p2 = (uint8_t)hi;
		return true;
	}

	void post_local(uint32_t f, uint8_t j)
	{
		if (posted.size() == f) posted.push_back(j);
		uint32_t half = (f & 0xFFFF) << 16 | (uint32_t)sess << 8 | j;
		mb.wr(ring_off(MB_LOCAL, f), (uint64_t)half << 32 | half);
	}

	void post_crc(uint32_t f, uint32_t c)
	{
		uint64_t w = (uint64_t)((f & 0xFFFF) << 16 | (c >> 16)) << 32 | ((f & 0xFFFF) << 16 | (c & 0xFFFF));
		mb.wr(ring_off(MB_CRC, f), w);
	}

	void apply(uint8_t p1, uint8_t p2)
	{
		cur1 = p1; cur2 = p2;
		game = game * 31 + (uint32_t)(p1 | p2 << 8) + 1;
		seen.push_back({p1, p2});
	}

	void step(uint64_t now)
	{
		uint64_t ctrl = mb.rd(MB_CTRL);
		bool en = ctrl & 1, run = ctrl & 2;

		switch (state)
		{
		case FS_IDLE:
			if (en) { state = FS_ARMED; sess = (uint8_t)(ctrl >> 8); frame = 0; error = 0; stalls = 0; have0 = have1 = false; status(); }
			break;
		case FS_ARMED:
			if (!en) { state = FS_IDLE; status(); }
			else if (run) { state = FS_PRIME; status(); }
			break;
		case FS_PRIME:
			if (!en) { state = FS_IDLE; status(); break; }
			if (!have0) have0 = fetch(0, &a1, &a2);
			if (have0 && !have1) have1 = fetch(1, &b1, &b2);
			if (have0 && have1)
			{
				state = FS_RUN; frame = 0;
				apply(a1, a2);
				a1 = b1; a2 = b2; have1 = false;
				post_local(0, pad(now));
				next_tick = now + frame_ms;
				status();
			}
			break;
		case FS_RUN:
			if (!en) { state = FS_IDLE; error |= FE_CTRL_DROP; status(); break; }
			if (!have0) have0 = fetch(frame + 1, &a1, &a2);
			else if (!have1) have1 = fetch(frame + 2, &b1, &b2);
			if (now >= next_tick)
			{
				if (!have0)
				{
					// real core pauses in vblank and resumes a whole frame later
					if (!stalled) { stalls++; stalled = true; }
					next_tick = now + frame_ms;
					break;
				}
				stalled = false;
				uint32_t c = game ^ (corrupt_crc_at == (int)frame ? 1u : 0u);
				post_crc(frame, c);
				frame++;
				apply(a1, a2);
				have0 = have1; a1 = b1; a2 = b2; have1 = false;
				post_local(frame, pad(now));
				next_tick += frame_ms;
				status();
			}
			break;
		default:
			if (!en) { state = FS_IDLE; status(); }
			break;
		}
	}
};

// ---------------------------------------------------------------------------
// Simulated network between exactly two endpoints

struct Net
{
	struct Msg { uint64_t at; int to; std::vector<uint8_t> data; };
	std::vector<Msg> inflight;
	uint64_t now = 0;
	int      loss_pct = 0;
	uint32_t delay_ms = 2, jitter_ms = 0;
	bool     cut = false;
	std::function<bool(int from, const uint8_t *, size_t)> drop_if;   // targeted drops

	void deliver(int from, const uint8_t *b, size_t n)
	{
		if (cut) return;
		if (drop_if && drop_if(from, b, n)) return;
		if (loss_pct && (int)(rnd() % 100) < loss_pct) return;
		uint64_t at = now + delay_ms + (jitter_ms ? rnd() % (2 * jitter_ms + 1) : 0) - (jitter_ms ? jitter_ms : 0);
		inflight.push_back({at, 1 - from, std::vector<uint8_t>(b, b + n)});
	}

	int take(int to, uint8_t *buf, size_t cap)
	{
		// earliest due message first: jitter reorders packets
		int best = -1;
		for (size_t i = 0; i < inflight.size(); i++)
			if (inflight[i].to == to && inflight[i].at <= now && (best < 0 || inflight[i].at < inflight[best].at)) best = (int)i;
		if (best < 0) return -1;
		size_t n = inflight[best].data.size() < cap ? inflight[best].data.size() : cap;
		memcpy(buf, inflight[best].data.data(), n);
		inflight.erase(inflight.begin() + best);
		return (int)n;
	}
};

struct End : Transport
{
	Net *net; int me;
	End(Net *n, int i) : net(n), me(i) {}
	void send(const uint8_t *b, size_t n) override { net->deliver(me, b, n); }
	int  recv(uint8_t *b, size_t cap) override { return net->take(me, b, cap); }
	void lock_peer() override {}
};

static LocalInfo make_info()
{
	LocalInfo li {};
	memcpy(li.core_build, "NES_20261030____", 16);
	memset(li.rom_md5, 0xAB, 16);
	li.settings.ram_clear = 1;
	li.settings.cheats_off = 1;
	li.settings.sys_type = 0;
	li.rom_region = 0;
	return li;
}

// Runs host+join until both have played `frames` frames or something ends.
struct Pair
{
	Net net;
	End ea { &net, 0 }, eb { &net, 1 };
	FakeFpga fa { 0 }, fb { 1 };
	Session a, b;
	uint64_t now = 0;

	Pair(uint8_t delay = 3, Timing t = Timing())
		: a(M_HOST, delay, fa.mb, &ea, nullptr, 0x42, t),
		  b(M_JOIN, 2, fb.mb, &eb, nullptr, 0, t)
	{
		a.set_local(make_info());
		b.set_local(make_info());
	}

	void step()
	{
		now++;
		net.now = now;
		fa.step(now); fb.step(now);
		a.step(now); b.step(now);
		// the main thread's ROM reload takes a little while
		if (a.reload_requested() && (now % 50) == 0) a.reload_done(now);
		if (b.reload_requested() && (now % 70) == 0) b.reload_done(now);
	}

	bool run_until(std::function<bool()> done, uint64_t limit_ms)
	{
		uint64_t end = now + limit_ms;
		while (now < end && !done()) step();
		return done();
	}
};

// ---------------------------------------------------------------------------

static void test_packets()
{
	printf("packets\n");
	uint8_t buf[MAX_PACKET];
	Packet p {}, q;

	p.type = P_INPUT; p.session = 7; p.input.first_frame = 0xDEADBEEF; p.input.count = 3;
	p.input.joy[0] = 1; p.input.joy[1] = 2; p.input.joy[2] = 3;
	size_t n = encode(p, buf, sizeof(buf));
	CHECK(n == 4 + 2 + 4 + 1 + 3);
	CHECK(decode(buf, n, &q) && q.type == P_INPUT && q.session == 7 && q.input.first_frame == 0xDEADBEEF && q.input.count == 3 && q.input.joy[2] == 3);
	CHECK(!decode(buf, n - 1, &q));                   // truncated
	buf[n] = 0; CHECK(!decode(buf, n + 1, &q));       // trailing byte
	buf[0] ^= 1; CHECK(!decode(buf, n, &q));          // bad magic

	p.input.count = 0;  CHECK(encode(p, buf, sizeof(buf)) == 0);
	p.input.count = 17; CHECK(encode(p, buf, sizeof(buf)) == 0);

	Packet h {}; h.type = P_HELLO_ACK; h.session = 9; h.hello.version = 1; h.hello.settings = 0x1234; h.hello.delay = 4; h.hello.accept = 1; h.hello.reason = 0;
	memset(h.hello.rom_md5, 0x5A, 16);
	n = encode(h, buf, sizeof(buf));
	CHECK(n > 0 && decode(buf, n, &q) && q.hello.settings == 0x1234 && q.hello.delay == 4 && q.hello.accept == 1 && q.hello.rom_md5[15] == 0x5A);

	Packet c {}; c.type = P_CRC; c.crc.frame = 77; c.crc.crc = 0xCAFEF00D;
	n = encode(c, buf, sizeof(buf));
	CHECK(decode(buf, n, &q) && q.crc.frame == 77 && q.crc.crc == 0xCAFEF00D);

	// a count field claiming more bytes than the packet holds must not be read
	uint8_t evil[] = {0x4E, 0x4E, 0x50, 0x31, P_INPUT, 1, 0, 0, 0, 0, 16, 1, 2};
	CHECK(!decode(evil, sizeof(evil), &q));

	// fuzz: random buffers never crash and rarely decode
	int ok = 0;
	for (int i = 0; i < 200000; i++)
	{
		size_t len = rnd() % 80;
		for (size_t k = 0; k < len; k++) buf[k] = (uint8_t)rnd();
		if (i & 1) { buf[0] = 0x4E; buf[1] = 0x4E; buf[2] = 0x50; buf[3] = 0x31; }
		ok += decode(buf, len, &q);
	}
	printf("  fuzz: %d of 200000 random buffers decoded\n", ok);
}

static void test_mailbox_words()
{
	printf("mailbox words\n");
	uint64_t w = input_word(0x12345, 0x5A, 0x81, 0x42);
	CHECK((uint32_t)w == ((0x2345u << 16) | (0x5A << 8) | 0x81));
	CHECK((uint32_t)(w >> 32) == ((0x2345u << 16) | (0x5A << 8) | 0x42));

	uint8_t j;
	uint32_t half = (7u << 16) | (0x5A << 8) | 0x99;
	CHECK(decode_local((uint64_t)half << 32 | half, 7, 0x5A, &j) && j == 0x99);
	CHECK(!decode_local((uint64_t)half << 32 | half, 8, 0x5A, &j));            // wrong frame
	CHECK(!decode_local((uint64_t)half << 32 | half, 7, 0x5B, &j));            // wrong session
	uint32_t old = (((7u - 256) & 0xFFFF) << 16) | (0x5A << 8) | 0x11;   // entry from 256 frames ago
	CHECK(!decode_local((uint64_t)half << 32 | (old & 0xFFFFFFFF), 7, 0x5A, &j)); // torn
	CHECK(!decode_local(INVALID_WORD, 0, 0, &j));
	CHECK(!decode_local(INVALID_WORD, 0xFFFF, 0, &j));

	uint32_t c;
	CHECK(decode_crc(((uint64_t)(3u << 16 | 0xCAFE) << 32) | (3u << 16 | 0xF00D), 3, &c) && c == 0xCAFEF00D);
	CHECK(!decode_crc(((uint64_t)(3u << 16 | 0xCAFE) << 32) | (4u << 16 | 0xF00D), 3, &c));

	Status s = decode_status((uint64_t)1234 << 32 | (uint64_t)FS_RUN << 24 | (uint64_t)FE_RELOAD << 16 | 9);
	CHECK(s.frame == 1234 && s.state == FS_RUN && s.error == FE_RELOAD && s.stalls == 9);
}

static void test_settings()
{
	printf("settings and ROM checks\n");
	Settings s {}; s.ram_clear = 1; s.cheats_off = 1;
	CHECK(check_local(s, 0, 2) == REJ_OK);
	CHECK(check_local(s, 0, 1) == REJ_DELAY);
	CHECK(check_local(s, 0, 16) == REJ_DELAY);
	s.ram_clear = 0; CHECK(check_local(s, 0, 3) == REJ_RAM_CLEAR);
	s.ram_clear = 3; CHECK(check_local(s, 0, 3) == REJ_RAM_CLEAR);
	s.ram_clear = 2; s.cheats_off = 0; CHECK(check_local(s, 0, 3) == REJ_CHEATS);
	s.cheats_off = 1; s.sys_type = 3; CHECK(check_local(s, 0, 3) == REJ_SYSTEM);
	s.sys_type = 4; CHECK(check_local(s, 0, 3) == REJ_SYSTEM);
	s.sys_type = 0; CHECK(check_local(s, 2, 3) == REJ_SYSTEM);
	s.sys_type = 2; CHECK(check_local(s, 2, 3) == REJ_OK);      // forced PAL is fine

	uint8_t h[16] = {'N', 'E', 'S', 0x1A};
	CHECK(rom_region_from_header(h, 16, "nes") == 0);
	h[7] = 0x08; h[12] = 1; CHECK(rom_region_from_header(h, 16, "nes") == 1);
	h[12] = 3; CHECK(rom_region_from_header(h, 16, "nes") == 2);
	h[7] = 0x09; CHECK(rom_region_from_header(h, 16, "nes") == 3);
	CHECK(rom_region_from_header(h, 16, "FDS") == 3);
	CHECK(rom_region_from_header(h, 8, "nes") == 3);

	Settings x {}, y {}; y.overscan = 1;
	CHECK(pack_settings(x) != pack_settings(y));
}

static void check_same_inputs(Pair &P, uint8_t delay)
{
	size_t n = P.fa.seen.size() < P.fb.seen.size() ? P.fa.seen.size() : P.fb.seen.size();
	int bad = 0;
	for (size_t f = 0; f < n; f++) if (P.fa.seen[f] != P.fb.seen[f]) bad++;
	CHECKM(bad == 0, "%d of %zu frames saw different inputs", bad, n);
	CHECK(P.fa.seen[0] == std::make_pair((uint8_t)0, (uint8_t)0));
	CHECK(P.fa.seen.size() > delay);
	(void)delay;
}

static void test_session_clean()
{
	printf("session: clean LAN\n");
	Pair P(3);
	bool ok = P.run_until([&] { return P.fa.frame >= 3000 && P.fb.frame >= 3000; }, 120000);
	CHECKM(ok, "did not reach 3000 frames: A %s / B %s", P.a.message(), P.b.message());
	CHECK(P.a.phase() == PH_RUN && P.b.phase() == PH_RUN);
	CHECK(P.b.delay() == 3);                         // the host's delay wins
	CHECK(P.a.session_id() == 0x42 && P.b.session_id() == 0x42);
	CHECKM(P.a.crc_checked() > 2900, "only %u CRCs compared", P.a.crc_checked());
	CHECKM(P.fa.stalls == 0 && P.fb.stalls == 0, "stalls on a clean LAN: %u/%u", P.fa.stalls, P.fb.stalls);
	check_same_inputs(P, 3);

	// port mapping and delay: frame f sees host LOCAL[f-D] as player 1 and
	// join LOCAL[f-D] as player 2 (symmetric bugs would not desync, so check)
	int wrong = 0, nonzero = 0;
	for (size_t f = 3; f < 2900; f++)
	{
		if (P.fa.seen[f].first != P.fa.posted[f - 3] || P.fa.seen[f].second != P.fb.posted[f - 3]) wrong++;
		if (P.fa.seen[f].first != P.fa.seen[f].second) nonzero++;
	}
	CHECKM(wrong == 0, "%d frames with wrong port or delay", wrong);
	CHECK(nonzero > 1000);       // the two pads really differ
}

static void test_session_lossy()
{
	printf("session: 5%% loss, 30+-10 ms\n");
	rng_state = 777;
	Pair P(4);
	P.net.loss_pct = 5; P.net.delay_ms = 30; P.net.jitter_ms = 10;
	bool ok = P.run_until([&] { return P.fa.frame >= 3000 && P.fb.frame >= 3000; }, 300000);
	CHECKM(ok, "did not reach 3000 frames: A '%s' B '%s'", P.a.message(), P.b.message());
	CHECK(!P.a.failed() && !P.b.failed());
	CHECKM(P.a.crc_checked() > 2500, "only %u CRCs compared", P.a.crc_checked());
	check_same_inputs(P, 4);
	printf("  stalls A=%u B=%u over %u frames\n", P.fa.stalls, P.fb.stalls, P.fa.frame);
	CHECKM(P.fa.stalls < 300, "too many stalls: %u", P.fa.stalls);
}

static void test_reject_rom()
{
	printf("handshake: different ROM\n");
	Pair P(3);
	LocalInfo ia = make_info(), ib = make_info();
	ib.rom_md5[0] ^= 1;
	P.a.set_local(ia); P.b.set_local(ib);
	P.run_until([&] { return P.b.phase() == PH_DONE; }, 5000);
	CHECK(P.b.failed());
	CHECKM(strstr(P.b.message(), "Different ROM") != nullptr, "join says '%s'", P.b.message());
	CHECK(P.a.phase() == PH_HANDSHAKE);              // host keeps waiting
	CHECK(P.fa.state == FS_IDLE && P.fb.state == FS_IDLE);   // nothing armed
}

static void test_desync()
{
	printf("desync detection\n");
	Pair P(3);
	P.fb.corrupt_crc_at = 500;
	P.run_until([&] { return P.a.phase() == PH_DONE && P.b.phase() == PH_DONE; }, 60000);
	CHECKM(strstr(P.a.message(), "DESYNC at frame 500") || strstr(P.b.message(), "DESYNC at frame 500"),
	       "A '%s' B '%s'", P.a.message(), P.b.message());
	CHECK(P.a.failed() && P.b.failed());
	for (int i = 0; i < 5; i++) P.step();            // let the cores see CTRL=0
	CHECK(P.fa.state == FS_IDLE && P.fb.state == FS_IDLE);   // cores released to local play
}

static void test_connection_lost()
{
	printf("connection lost\n");
	Pair P(3);
	P.run_until([&] { return P.fa.frame >= 300; }, 60000);
	P.net.cut = true;
	uint64_t t0 = P.now;
	P.run_until([&] { return P.a.phase() == PH_DONE && P.b.phase() == PH_DONE; }, 20000);
	CHECKM(strstr(P.a.message(), "connection lost") != nullptr, "A '%s'", P.a.message());
	CHECKM(P.now - t0 < 7000, "took %llu ms", (unsigned long long)(P.now - t0));
}

static void test_outage_recovers()
{
	printf("half-second outage, then recovery\n");
	Pair P(2);
	P.run_until([&] { return P.fa.frame >= 300; }, 60000);
	P.net.cut = true;
	for (int i = 0; i < 500; i++) P.step();          // both sides stall, nothing new to send
	P.net.cut = false;
	bool ok = P.run_until([&] { return P.fa.frame >= 600 && P.fb.frame >= 600; }, 30000);
	CHECKM(ok && !P.a.failed() && !P.b.failed(), "A '%s' B '%s'", P.a.message(), P.b.message());
	CHECK(P.fa.stalls > 0);
	check_same_inputs(P, 2);
}

static void test_bye()
{
	printf("other player quits\n");
	Pair P(3);
	P.run_until([&] { return P.fa.frame >= 200; }, 60000);
	P.a.stop(P.now, "Netplay: stopped");
	CHECK(!P.a.failed());
	P.run_until([&] { return P.b.phase() == PH_DONE; }, 1000);
	CHECKM(strstr(P.b.message(), "other player left") != nullptr, "B '%s'", P.b.message());
}

static void test_lost_ack()
{
	printf("handshake: first HELLO_ACK lost\n");
	Pair P(3);
	int dropped = 0;
	P.net.drop_if = [&](int from, const uint8_t *b, size_t n) {
		Packet q;
		if (from == 0 && decode(b, n, &q) && q.type == P_HELLO_ACK && dropped < 2) { dropped++; return true; }
		return false;
	};
	bool ok = P.run_until([&] { return P.fa.frame >= 100 && P.fb.frame >= 100; }, 60000);
	CHECKM(ok, "A '%s' B '%s'", P.a.message(), P.b.message());
	CHECK(dropped == 2);
	check_same_inputs(P, 3);
}

static void test_record_replay()
{
	printf("record, then replay\n");
	Recording rec;
	{
		FakeFpga f(0);
		Session s(M_RECORD, 2, f.mb, nullptr, &rec, 0x31);
		s.set_local(make_info());
		uint64_t now = 0;
		while (f.frame < 1500 && now < 100000)
		{
			now++;
			f.step(now); s.step(now);
			if (s.reload_requested()) s.reload_done(now);
		}
		s.stop(now, "Netplay: recording saved");
		CHECK(rec.joy.size() >= 1500 && rec.crc.size() >= 1499);
	}
	printf("  recorded %zu frames, %zu CRCs\n", rec.joy.size(), rec.crc.size());

	for (int corrupt = 0; corrupt < 2; corrupt++)
	{
		FakeFpga f(1);                                  // different live pad: must be ignored
		if (corrupt) f.corrupt_crc_at = 1000;
		Session s(M_REPLAY, 2, f.mb, nullptr, &rec, 0x77);
		s.set_local(make_info());
		uint64_t now = 0;
		while (s.phase() != PH_DONE && now < 100000)
		{
			now++;
			f.step(now); s.step(now);
			if (s.reload_requested()) s.reload_done(now);
		}
		if (!corrupt)
		{
			CHECKM(!s.failed() && strstr(s.message(), "replay OK"), "replay: '%s'", s.message());
			CHECK(s.crc_checked() == rec.crc.size());
		}
		else CHECKM(s.failed() && strstr(s.message(), "replay DESYNC at frame 1000"), "corrupt replay: '%s'", s.message());
	}
}

static void test_core_without_netplay()
{
	printf("core without netplay support\n");
	FakeFpga f(0);
	f.mb.wr(MB_MAGIC, 0);                               // upstream core: no MAGIC
	Net net; End e(&net, 0);
	Session s(M_HOST, 3, f.mb, &e, nullptr, 1);
	s.set_local(make_info());
	for (uint64_t now = 1; now < 5000; now++) { f.step(now); s.step(now); }
	CHECK(s.phase() == PH_WAIT_CORE);
	CHECK(f.mb.rd(MB_CTRL) == 0);                       // never touched
}

static void test_bad_local_settings()
{
	printf("local settings refused before arming\n");
	FakeFpga f(0);
	Net net; End e(&net, 0);
	Session s(M_HOST, 3, f.mb, &e, nullptr, 1);
	LocalInfo li = make_info(); li.settings.ram_clear = 3;   // Random
	s.set_local(li);
	for (uint64_t now = 1; now < 100; now++) { f.step(now); s.step(now); }
	CHECK(s.failed() && strstr(s.message(), "RAM Clear"));
	CHECK(f.mb.rd(MB_CTRL) == 0);
}

int main()
{
	test_packets();
	test_mailbox_words();
	test_settings();
	test_session_clean();
	test_session_lossy();
	test_reject_rom();
	test_desync();
	test_connection_lost();
	test_outage_recovers();
	test_bye();
	test_lost_ack();
	test_record_replay();
	test_core_without_netplay();
	test_bad_local_settings();

	if (g_fail) { printf("FAIL: %d of %d checks\n", g_fail, g_checks); return 1; }
	printf("PASS: %d checks\n", g_checks);
	return 0;
}
