// netplay.cpp — NES lockstep netplay, Main_MiSTer integration (SPEC.md 7)
//
// Threading: everything that touches SPI or the OSD (status bits, ROM reload,
// Info boxes) runs on the main thread in netplay_poll()/netplay_note_file().
// The netplay thread owns the Session, the UDP socket and the DDR3 mailbox,
// which is plain memory and needs no SPI.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <poll.h>
#include <map>
#include <pthread.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include <atomic>
#include <mutex>
#include <string>

#include "../../user_io.h"
#include "../../shmem.h"
#include "../../file_io.h"
#include "../../menu.h"
#include "md5.h"

#include "netplay.h"
#include "netplay_proto.h"
#include "netplay_session.h"

using namespace netplay;

// ---------------------------------------------------------------------------
// Configuration: /media/fat/netplay.ini

struct Config
{
	Mode     mode = M_OFF;
	char     peer[128] = {};
	uint16_t port = 7845;
	uint8_t  delay = 2;
	char     file[512] = "";              // empty: one file per game, see recording_path()
	char     server[128] = {};            // netplay-server "host[:port]": rooms, relay, games
	char     room[64] = "mister";
	char     key[64] = {};
};

static bool load_config(Config *c)
{
	FILE *f = fopen(getFullPath("netplay.ini"), "r");
	if (!f) return false;

	char line[640];
	bool in_section = false;
	while (fgets(line, sizeof(line), f))
	{
		char *s = line;
		while (*s == ' ' || *s == '\t') s++;
		char *e = s + strcspn(s, ";#\r\n");
		while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
		*e = 0;
		if (!*s) continue;
		if (*s == '[') { in_section = !strcasecmp(s, "[netplay]"); continue; }
		if (!in_section) continue;

		char *eq = strchr(s, '=');
		if (!eq) continue;
		*eq = 0;
		char *k = s, *v = eq + 1;
		for (char *t = eq - 1; t >= k && (*t == ' ' || *t == '\t'); t--) *t = 0;
		while (*v == ' ' || *v == '\t') v++;

		if (!strcasecmp(k, "mode"))
		{
			c->mode = !strcasecmp(v, "host")   ? M_HOST
			        : !strcasecmp(v, "join")   ? M_JOIN
			        : !strcasecmp(v, "record") ? M_RECORD
			        : !strcasecmp(v, "replay") ? M_REPLAY : M_OFF;
		}
		else if (!strcasecmp(k, "peer"))  snprintf(c->peer, sizeof(c->peer), "%s", v);
		else if (!strcasecmp(k, "port"))  c->port = (uint16_t)strtoul(v, nullptr, 10);
		else if (!strcasecmp(k, "delay")) c->delay = (uint8_t)strtoul(v, nullptr, 10);
		else if (!strcasecmp(k, "file"))  snprintf(c->file, sizeof(c->file), "%s", v);
		else if (!strcasecmp(k, "server")) snprintf(c->server, sizeof(c->server), "%s", v);
		else if (!strcasecmp(k, "room") && *v) snprintf(c->room, sizeof(c->room), "%s", v);
		else if (!strcasecmp(k, "key"))   snprintf(c->key, sizeof(c->key), "%s", v);
	}
	fclose(f);
	for (char *t = c->room; *t; t++) if (*t == ' ') *t = '_';   // one word on the wire
	for (char *t = c->key; *t; t++) if (*t == ' ') *t = '_';
	return true;
}

// "host:port" or "host" -> host, port
static void split_hostport(const char *in, uint16_t def, char *host, size_t cap, uint16_t *port)
{
	snprintf(host, cap, "%s", in);
	*port = def;
	char *c = strrchr(host, ':');
	if (c) { *c = 0; *port = (uint16_t)strtoul(c + 1, nullptr, 10); if (!*port) *port = def; }
}

// ---------------------------------------------------------------------------
// UDP

class Udp : public Transport
{
public:
	bool open_socket(uint16_t port, const char *peer)
	{
		fd_ = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (fd_ < 0) return false;
		int one = 1;
		setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

		sockaddr_in a {};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		a.sin_port = htons(peer && *peer ? 0 : port);   // host listens on port, join uses any
		if (bind(fd_, (sockaddr *)&a, sizeof(a)) < 0) return false;

		if (peer && *peer)
		{
			addrinfo hints {}, *res = nullptr;
			hints.ai_family = AF_INET;
			hints.ai_socktype = SOCK_DGRAM;
			char ps[8];
			snprintf(ps, sizeof(ps), "%u", port);
			if (getaddrinfo(peer, ps, &hints, &res) || !res) return false;
			memcpy(&peer_, res->ai_addr, sizeof(peer_));
			freeaddrinfo(res);
			have_peer_ = locked_ = true;
		}
		return true;
	}

	// Through a netplay-server: both sides send only to the server, which pairs
	// host and join of a room and relays the session packets unchanged.
	bool open_server(const char *server, uint16_t def_port, const char *key, const char *room, bool host)
	{
		fd_ = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (fd_ < 0) return false;
		sockaddr_in a {};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		if (bind(fd_, (sockaddr *)&a, sizeof(a)) < 0) return false;

		char h[128];
		uint16_t port;
		split_hostport(server, def_port, h, sizeof(h), &port);
		addrinfo hints {}, *res = nullptr;
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_DGRAM;
		char ps[8];
		snprintf(ps, sizeof(ps), "%u", port);
		if (getaddrinfo(h, ps, &hints, &res) || !res) return false;
		memcpy(&peer_, res->ai_addr, sizeof(peer_));
		freeaddrinfo(res);
		have_peer_ = locked_ = server_ = true;
		snprintf(room_, sizeof(room_), "%s", room);
		snprintf(reg_, sizeof(reg_), "NPS1 REG %s %s %s", *key ? key : "-", room, host ? "host" : "join");
		register_now();
		return true;
	}

	// A message for the OSD, once per change (server replies)
	const char *take_notice()
	{
		if (notice_seq_ == notice_shown_) return nullptr;
		notice_shown_ = notice_seq_;
		return notice_;
	}

	~Udp() override { if (fd_ >= 0) close(fd_); }

	void send(const uint8_t *buf, size_t len) override
	{
		if (fd_ < 0 || !have_peer_) return;
		sendto(fd_, buf, len, 0, (sockaddr *)&peer_, sizeof(peer_));
	}

	int recv(uint8_t *buf, size_t cap) override
	{
		// registration until the server answers, then a keepalive for the room
		// and the NAT mapping
		if (server_ && now_ms() - t_reg_ >= (registered_ ? 3000u : 1000u)) register_now();
		for (;;)
		{
			sockaddr_in from {};
			socklen_t fl = sizeof(from);
			ssize_t n = recvfrom(fd_, buf, cap, MSG_DONTWAIT, (sockaddr *)&from, &fl);
			if (n < 0) return -1;
			if (server_ && n >= 5 && !memcmp(buf, "NPS1 ", 5))
			{
				if (from.sin_addr.s_addr == peer_.sin_addr.s_addr && from.sin_port == peer_.sin_port)
					server_reply((const char *)buf, (size_t)n);
				continue;
			}
			if (locked_)
			{
				// ignore everyone but the peer once a session is agreed
				if (from.sin_addr.s_addr != peer_.sin_addr.s_addr || from.sin_port != peer_.sin_port) continue;
			}
			else
			{
				peer_ = from;
				have_peer_ = true;
			}
			return (int)n;
		}
	}

	void lock_peer() override { if (have_peer_) locked_ = true; }

private:
	static uint64_t now_ms()
	{
		timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
	}

	void register_now()
	{
		t_reg_ = now_ms();
		sendto(fd_, reg_, strlen(reg_), 0, (sockaddr *)&peer_, sizeof(peer_));
	}

	void server_reply(const char *b, size_t n)
	{
		char r[96];
		snprintf(r, sizeof(r), "%.*s", (int)(n < sizeof(r) - 1 ? n : sizeof(r) - 1), b);
		char text[96];
		if (!strncmp(r, "NPS1 OK", 7))
		{
			if (registered_) return;
			registered_ = true;
			snprintf(text, sizeof(text), "Netplay: server, room %s", room_);
		}
		else if (!strncmp(r, "NPS1 ERR ", 9))
		{
			registered_ = false;
			snprintf(text, sizeof(text), "Netplay: server: %.70s", r + 9);
		}
		else return;
		if (!strcmp(text, notice_)) return;
		snprintf(notice_, sizeof(notice_), "%s", text);
		notice_seq_++;
	}

	int fd_ = -1;
	sockaddr_in peer_ {};
	bool have_peer_ = false, locked_ = false;
	bool server_ = false, registered_ = false;
	uint64_t t_reg_ = 0;
	char reg_[200] = {}, room_[64] = {};
	char notice_[96] = {};
	uint32_t notice_seq_ = 0, notice_shown_ = 0;
};

// ---------------------------------------------------------------------------
// Recordings (.npr): "NPR2", rom md5[16], u8 delay, u32 frames, joy[frames], u32 crcs, crc[crcs]

static bool save_recording(const char *path, const Recording &r, const uint8_t *md5)
{
	// the folder may not exist yet (first recording)
	std::string dir = getFullPath(path);
	size_t slash = dir.rfind('/');
	if (slash != std::string::npos && slash > 0) { dir.resize(slash); mkdir(dir.c_str(), 0777); }

	FILE *f = fopen(getFullPath(path), "wb");
	if (!f) return false;
	uint32_t n = (uint32_t)r.joy.size(), m = (uint32_t)r.crc.size();
	bool ok = fwrite("NPR2", 4, 1, f) == 1 && fwrite(md5, 16, 1, f) == 1
	       && fwrite(&r.delay, 1, 1, f) == 1 && fwrite(&n, 4, 1, f) == 1 && (!n || fwrite(r.joy.data(), n, 1, f) == 1)
	       && fwrite(&m, 4, 1, f) == 1 && (!m || fwrite(r.crc.data(), 4 * m, 1, f) == 1);
	fclose(f);
	return ok;
}

static bool load_recording(const char *path, Recording *r, uint8_t *md5)
{
	FILE *f = fopen(getFullPath(path), "rb");
	if (!f) return false;
	char magic[4];
	uint32_t n = 0, m = 0;
	bool ok = fread(magic, 4, 1, f) == 1 && !memcmp(magic, "NPR2", 4) && fread(md5, 16, 1, f) == 1
	       && fread(&r->delay, 1, 1, f) == 1 && r->delay >= 2 && r->delay <= 15
	       && fread(&n, 4, 1, f) == 1 && n < 10000000;
	if (ok) { r->joy.resize(n); ok = !n || fread(r->joy.data(), n, 1, f) == 1; }
	if (ok) ok = fread(&m, 4, 1, f) == 1 && m < 10000000;
	if (ok) { r->crc.resize(m); ok = !m || fread(r->crc.data(), 4 * m, 1, f) == 1; }
	fclose(f);
	return ok;
}

// ---------------------------------------------------------------------------
// Shared state between the main thread and the netplay thread

static Config            cfg;
static pthread_t         thread;
static bool              thread_running = false;
static bool              nes_armed = false;  // an NES core is loaded; the thread starts with the first netplay ROM
static std::atomic<bool> quit { false };

static std::mutex        info_mtx;          // guards the fields below
static LocalInfo         rom_info;
static std::string       rom_path;
static unsigned char     rom_index = 0;
static char              rom_opensave = 0;
static uint32_t          rom_seq = 0;        // bumps on every user ROM load
static Mode              rom_mode = M_OFF;   // session mode for that ROM (OSD, else netplay.ini)

static std::atomic<bool> reload_req { false };
static std::atomic<bool> reload_done { false };
static bool              own_reload = false; // main thread only

static std::mutex        msg_mtx;
static char              msg_text[96];
static uint32_t          msg_seq = 0, msg_shown = 0;

static uint64_t now_ms()
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void post_message(const char *m)
{
	std::lock_guard<std::mutex> g(msg_mtx);
	snprintf(msg_text, sizeof(msg_text), "%s", m);
	msg_seq++;
}

static void *netplay_thread(void *)
{
	volatile uint8_t *mem = (volatile uint8_t *)shmem_map(MB_PHYS, MB_SIZE);
	if (!mem) { post_message("Netplay: cannot map DDR3 mailbox"); return nullptr; }
	Mailbox mb { mem };

	Session  *s = nullptr;
	Udp      *udp = nullptr;
	Recording rec;
	uint8_t   md5[16] = {};
	char      rec_path[512] = "";   // this session's recording file
	Mode      mode = M_OFF;         // this session's mode
	uint32_t  seen_rom = 0, seen_msg = 0;
	bool      saved = false;

	while (!quit)
	{
		uint64_t now = now_ms();

		// A ROM loaded from the OSD starts a fresh session.
		uint32_t seq;
		{
			std::lock_guard<std::mutex> g(info_mtx);
			seq = rom_seq;
		}
		if (seq != seen_rom)
		{
			seen_rom = seq;
			if (s)
			{
				s->stop(now, "Netplay: new ROM");
				if (mode == M_RECORD && !saved && !rec.joy.empty())
					post_message(save_recording(rec_path, rec, md5) ? "Netplay: recording saved" : "Netplay: cannot save recording");
				delete s;
				s = nullptr;
			}
			delete udp; udp = nullptr;
			rec = Recording();
			saved = false;
			reload_req = false;
			reload_done = false;

			LocalInfo li;
			{
				std::lock_guard<std::mutex> g(info_mtx);
				li = rom_info;
				mode = rom_mode;
				recording_path(rec_path, sizeof(rec_path), cfg.file, rom_path.c_str());
			}
			memcpy(md5, li.rom_md5, 16);

			bool ok = mode != M_OFF;      // OSD "Off": no session for this ROM
			if (mode == M_JOIN && !cfg.peer[0] && !cfg.server[0])
			{
				post_message("Netplay: Join needs peer= or server= in netplay.ini");
				ok = false;
			}
			else if ((mode == M_HOST || mode == M_JOIN) && cfg.server[0])
			{
				udp = new Udp();
				if (!udp->open_server(cfg.server, cfg.port, cfg.key, cfg.room, mode == M_HOST))
				{
					post_message("Netplay: cannot reach server (check server=)");
					ok = false;
				}
			}
			else if (mode == M_HOST || mode == M_JOIN)
			{
				udp = new Udp();
				if (!udp->open_socket(cfg.port, mode == M_JOIN ? cfg.peer : nullptr))
				{
					post_message(mode == M_JOIN ? "Netplay: cannot reach peer (check peer=)" : "Netplay: cannot open port");
					ok = false;
				}
			}
			else if (mode == M_REPLAY)
			{
				uint8_t rmd5[16];
				if (!load_recording(rec_path, &rec, rmd5)) { post_message("Netplay: cannot read recording"); ok = false; }
				else if (memcmp(rmd5, li.rom_md5, 16)) { post_message("Netplay: recording is for another ROM"); ok = false; }
			}

			if (ok)
			{
				uint8_t seed = (uint8_t)((now ^ (now >> 8) ^ getpid()) | 1);
				s = new Session(mode, cfg.delay, mb, udp, &rec, seed);
				s->set_local(li);
			}
		}

		if (s)
		{
			s->step(now);
			if (s->reload_requested() && !reload_req && !reload_done) reload_req = true;
			if (reload_done.exchange(false)) s->reload_done(now);
			if (s->msg_seq() != seen_msg) { seen_msg = s->msg_seq(); post_message(s->message()); }
			if (udp)
				if (const char *n = udp->take_notice()) post_message(n);

			// Only a recording that has frames: a session refused at the start
			// would overwrite the last good file, and hide the reason on the OSD.
			if (mode == M_RECORD && s->phase() == PH_DONE && !saved)
			{
				saved = true;
				if (!rec.joy.empty())
					post_message(save_recording(rec_path, rec, md5) ? "Netplay: recording saved" : "Netplay: cannot save recording");
			}
		}

		usleep(1000);
	}

	if (s)
	{
		s->stop(now_ms(), "Netplay: stopped");
		if (mode == M_RECORD && !saved && !rec.joy.empty()) save_recording(rec_path, rec, md5);
		delete s;
	}
	delete udp;
	mb.wr(MB_CTRL, 0);
	shmem_unmap((void *)mem, MB_SIZE);
	return nullptr;
}

// ---------------------------------------------------------------------------
// Main-thread side

// ---------------------------------------------------------------------------
// Games from the server: its roms folder is copied into a RAM folder (tmpfs)
// inside the NES games folder, "_Netplay server", so the OSD file browser shows
// them and nothing is written to the SD card. Its catalog (versions everyone
// brings themselves) is kept in memory to warn about a different version.

static std::string        srv_dir;            // the RAM folder
static bool               srv_mounted = false;
static pthread_t          dl_thread;
static bool               dl_running = false;
static std::atomic<bool>  dl_quit { false };
static std::mutex         cat_mtx;
static std::map<std::string, std::string> catalog;   // md5 hex -> name

static std::string url_enc(const char *in)
{
	std::string out;
	for (const unsigned char *p = (const unsigned char *)in; *p; p++)
	{
		if (isalnum(*p) || strchr("-_.~", *p)) out += (char)*p;
		else { char h[4]; snprintf(h, sizeof(h), "%%%02X", *p); out += h; }
	}
	return out;
}

static std::string md5_hex(const uint8_t *d)
{
	char h[33];
	for (int i = 0; i < 16; i++) snprintf(h + 2 * i, 3, "%02x", d[i]);
	return h;
}

// Blocking HTTP/1.0 GET to the server's TCP port; 5 s timeouts. Body in *out.
static bool http_get(const std::string &path, std::string *out, size_t limit)
{
	char h[128];
	uint16_t port;
	split_hostport(cfg.server, cfg.port, h, sizeof(h), &port);
	addrinfo hints {}, *res = nullptr;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	char ps[8];
	snprintf(ps, sizeof(ps), "%u", port);
	if (getaddrinfo(h, ps, &hints, &res) || !res) return false;
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	bool ok = fd >= 0;
	if (ok && connect(fd, res->ai_addr, res->ai_addrlen) < 0)
	{
		pollfd pf { fd, POLLOUT, 0 };
		int err = 0;
		socklen_t el = sizeof(err);
		ok = errno == EINPROGRESS && poll(&pf, 1, 5000) == 1
		  && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) && !err;
	}
	freeaddrinfo(res);
	if (!ok) { if (fd >= 0) close(fd); return false; }
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
	timeval tv { 5, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + h + "\r\nConnection: close\r\n\r\n";
	std::string resp;
	ok = ::send(fd, req.data(), req.size(), MSG_NOSIGNAL) == (ssize_t)req.size();
	char buf[4096];
	while (ok && !dl_quit)
	{
		ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
		if (n == 0) break;
		if (n < 0 || resp.size() + n > limit + 4096) { ok = false; break; }
		resp.append(buf, n);
	}
	close(fd);
	size_t body = resp.find("\r\n\r\n");
	if (!ok || dl_quit || body == std::string::npos || (resp.compare(0, 12, "HTTP/1.1 200") && resp.compare(0, 12, "HTTP/1.0 200")))
		return false;
	*out = resp.substr(body + 4);
	return true;
}

// "md5 rest" lines
static void for_lines(const std::string &text, void (*fn)(const std::string &md5, const std::string &rest, void *), void *arg)
{
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t end = text.find('\n', pos);
		if (end == std::string::npos) end = text.size();
		std::string line = text.substr(pos, end - pos);
		pos = end + 1;
		size_t sp = line.find(' ');
		if (sp == 32) fn(line.substr(0, 32), line.substr(33), arg);
	}
}

static void *download_thread(void *)
{
	std::string key = "key=" + url_enc(cfg.key[0] ? cfg.key : "-");
	int got = 0, offered = 0;
	std::string list;
	if (srv_mounted && http_get("/roms?" + key, &list, 1 << 20))
	{
		struct Ctx { int *got, *offered; const std::string *key; } ctx { &got, &offered, &key };
		for_lines(list, [](const std::string &md5, const std::string &rest, void *a) {
			Ctx *c = (Ctx *)a;
			if (dl_quit) return;
			size_t sp = rest.find(' ');                   // "size name"
			if (sp == std::string::npos) return;
			std::string name = rest.substr(sp + 1);
			unsigned long size = strtoul(rest.c_str(), nullptr, 10);
			if (name.empty() || name[0] == '.' || name.find('/') != std::string::npos || size > (4u << 20)) return;
			(*c->offered)++;
			std::string data;
			if (!http_get("/rom?" + *c->key + "&name=" + url_enc(name.c_str()), &data, 4u << 20)) return;
			MD5Context m;
			uint8_t d[16];
			MD5Init(&m);
			MD5Update(&m, (const unsigned char *)data.data(), (unsigned)data.size());
			MD5Final(d, &m);
			if (md5_hex(d) != md5) return;
			std::string path = srv_dir + "/" + name;
			FILE *f = fopen(path.c_str(), "wb");
			if (!f) return;
			bool w = fwrite(data.data(), 1, data.size(), f) == data.size();
			fclose(f);
			if (!w) { unlink(path.c_str()); return; }
			(*c->got)++;
			std::lock_guard<std::mutex> g(cat_mtx);
			catalog[md5] = name;
		}, &ctx);
	}

	std::string cat;
	if (!dl_quit && http_get("/catalog?" + key, &cat, 1 << 20))
		for_lines(cat, [](const std::string &md5, const std::string &rest, void *) {
			std::lock_guard<std::mutex> g(cat_mtx);
			catalog[md5] = rest;
		}, nullptr);

	if (dl_quit) return nullptr;
	char text[96];
	if (offered && got < offered) snprintf(text, sizeof(text), "Netplay: %d of %d server games loaded", got, offered);
	else if (got) snprintf(text, sizeof(text), "Netplay: %d games in _Netplay server", got);
	else if (list.empty() && cat.empty()) snprintf(text, sizeof(text), "Netplay: no answer from server (check server=, key=)");
	else return nullptr;
	post_message(text);
	return nullptr;
}

// Main thread, at core load.
static void server_games_start()
{
	srv_dir = std::string(getFullPath(user_io_get_core_path(nullptr, 0))) + "/_Netplay server";
	mkdir(srv_dir.c_str(), 0755);
	umount2(srv_dir.c_str(), MNT_DETACH);         // a RAM folder left over from a crash
	srv_mounted = !mount("tmpfs", srv_dir.c_str(), "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=48m,mode=0755");
	if (!srv_mounted) post_message("Netplay: no RAM folder for server games");
	{
		std::lock_guard<std::mutex> g(cat_mtx);
		catalog.clear();
	}
	dl_quit = false;
	dl_running = pthread_create(&dl_thread, nullptr, download_thread, nullptr) == 0;
}

static void server_games_stop()
{
	dl_quit = true;
	if (dl_running) pthread_join(dl_thread, nullptr);
	dl_running = false;
	if (srv_mounted) umount2(srv_dir.c_str(), MNT_DETACH);   // the games are gone with it
	srv_mounted = false;
}

static bool is_nes_core()
{
	return !strcasecmp(user_io_get_core_name(), "NES");
}

static void core_build(uint8_t out[16])
{
	memset(out, 0, 16);
	for (int i = 0; ; i++)
	{
		char *p = user_io_get_confstr(i);
		if (!p) break;
		if (p[0] == 'V' && p[1] == ',') { strncpy((char *)out, p + 2, 16); break; }
	}
}

static bool md5_file(const char *path, uint8_t out[16], uint8_t *hdr, size_t hdr_len)
{
	FILE *f = fopen(getFullPath(path), "rb");
	if (!f) return false;
	MD5Context ctx;
	MD5Init(&ctx);
	uint8_t buf[16384];
	size_t n, total = 0;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
	{
		if (hdr && total == 0) memcpy(hdr, buf, n < hdr_len ? n : hdr_len);
		MD5Update(&ctx, buf, (unsigned)n);
		total += n;
	}
	fclose(f);
	MD5Final(out, &ctx);
	return true;
}

static void start_thread();

void netplay_note_file(const char *name, unsigned char index, char opensave)
{
	if (!nes_armed || own_reload || !is_nes_core()) return;
	// Only the game slot ("FS,NESFDSNSF", OSD index 1) starts a session. Index 0
	// is boot0.rom, 2 the FDS BIOS, 3 a custom palette.
	if ((index & 0x3F) != 1) return;

	// OSD "Netplay" [89:88]: 0 netplay.ini, 1 Off, 2 Host, 3 Join
	static const Mode osd_modes[4] = { M_OFF, M_OFF, M_HOST, M_JOIN };
	uint32_t osd = user_io_status_get("[89:88]");
	Mode mode = osd ? osd_modes[osd & 3] : cfg.mode;
	if (mode == M_OFF && !thread_running) return;   // nothing to stop, nothing to start

	LocalInfo li {};
	uint8_t hdr[16] = {};
	if (!md5_file(name, li.rom_md5, hdr, sizeof(hdr))) return;
	if (cfg.server[0])
	{
		std::lock_guard<std::mutex> g(cat_mtx);
		if (!catalog.empty() && !catalog.count(md5_hex(li.rom_md5)))
			post_message("Netplay: not the server's version of this game");
	}
	const char *dot = strrchr(name, '.');
	li.rom_region = rom_region_from_header(hdr, sizeof(hdr), dot ? dot + 1 : "");
	core_build(li.core_build);

	// .sav next to the other saves, same base name
	const char *base = strrchr(name, '/');
	std::string sav = std::string("saves/NES/") + (base ? base + 1 : name);
	size_t d = sav.rfind('.');
	if (d != std::string::npos) sav.resize(d);
	sav += ".sav";
	if (!md5_file(sav.c_str(), li.sav_md5, nullptr, 0)) memset(li.sav_md5, 0, 16);

	li.settings.sys_type   = (uint8_t)user_io_status_get("[72:70]");
	li.settings.ram_clear  = (uint8_t)user_io_status_get("[66:65]");
	li.settings.ppu_reset  = (uint8_t)user_io_status_get("[64]");
	li.settings.extra_spr  = (uint8_t)user_io_status_get("[25]");
	li.settings.mask_edges = (uint8_t)user_io_status_get("[28:27]");
	li.settings.overscan   = (uint8_t)user_io_status_get("[68:67]");
	li.settings.cheats_off = (uint8_t)user_io_status_get("[20]");
	li.settings.debug_dots = (uint8_t)user_io_status_get("[69]");

	{
		std::lock_guard<std::mutex> g(info_mtx);
		rom_info = li;
		rom_path = name;
		rom_index = index;
		rom_opensave = opensave;
		rom_mode = mode;
		rom_seq++;
	}
	if (!thread_running) start_thread();   // it sees rom_seq != 0 and starts the session
}

static void start_thread()
{
	quit = false;
	reload_req = false;
	reload_done = false;
	if (pthread_create(&thread, nullptr, netplay_thread, nullptr) == 0) thread_running = true;
	else printf("netplay: cannot start thread\n");
}

// A core was loaded. netplay.ini is optional: without it the OSD "Netplay"
// option can still host (port 7845, delay 2); Join needs its peer=.
void netplay_start(void)
{
	if (thread_running || !is_nes_core()) return;
	cfg = Config();
	load_config(&cfg);
	nes_armed = true;
	if (cfg.server[0]) server_games_start();
}

void netplay_stop(void)
{
	nes_armed = false;
	server_games_stop();
	if (!thread_running) return;
	quit = true;
	pthread_join(thread, nullptr);
	thread_running = false;
}

void netplay_poll(void)
{
	if (!thread_running) return;

	if (reload_req)
	{
		std::string path;
		unsigned char index;
		char opensave;
		{
			std::lock_guard<std::mutex> g(info_mtx);
			path = rom_path;
			index = rom_index;
			opensave = rom_opensave;
		}
		own_reload = true;                 // keep netplay_note_file from starting a new session
		// same opensave as the user's load, so the .sav is mounted and loaded again
		user_io_file_tx(path.c_str(), index, opensave);
		own_reload = false;
		reload_done = true;                // before clearing the request, so the
		reload_req = false;                // thread never sees both false and asks again
	}

	char text[96];
	bool show = false;
	{
		std::lock_guard<std::mutex> g(msg_mtx);
		if (msg_seq != msg_shown) { msg_shown = msg_seq; snprintf(text, sizeof(text), "%s", msg_text); show = true; }
	}
	if (show)
	{
		printf("%s\n", text);
		Info(text, 3000);
		// Same text in a file, so a test run can be checked without looking at the TV.
		std::string log = getFullPath("netplay");
		mkdir(log.c_str(), 0777);
		log += "/netplay.log";
		if (FILE *f = fopen(log.c_str(), "a"))
		{
			time_t t = time(nullptr);
			char ts[32];
			strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", localtime(&t));
			fprintf(f, "%s %s\n", ts, text);
			fclose(f);
		}
	}
}
