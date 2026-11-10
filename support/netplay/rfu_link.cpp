// rfu_link.cpp — reliable, ordered packets for the wireless adapter (SPEC.md 13.5).

#include "rfu_link.h"
#include <string.h>

const uint8_t RfuLink::VERSION;   // its address is sent (C++14 needs the definition)

namespace {
const uint8_t MAGIC[4] = { 'N', 'P', 'W', '1' };
const uint64_t RESEND_MS = 100, HELLO_MS = 500, KEEPALIVE_MS = 1000;
const size_t MAX_OUT = 1024;                   // unacked packets kept (more: the link is dead anyway)

int16_t diff(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b); }
void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
}

void RfuLink::put(uint8_t type, uint16_t seq, const uint8_t *data, size_t len)
{
	uint8_t pkt[HDR + MAX_PAYLOAD];
	if (len > MAX_PAYLOAD) len = MAX_PAYLOAD;
	memcpy(pkt, MAGIC, 4);
	pkt[4] = type;
	put16(pkt + 5, seq);
	put16(pkt + 7, (uint16_t)(expect_ - 1));   // everything before expect_ has arrived
	put16(pkt + 9, (uint16_t)len);
	if (len) memcpy(pkt + HDR, data, len);
	t_->send(pkt, HDR + len);
	sent_++;
	last_ack_ = now_;
	ack_due_ = false;
}

void RfuLink::send(const uint8_t *buf, size_t len)
{
	if (len > MAX_PAYLOAD) return;
	if (out_.size() >= MAX_OUT) out_.pop_front();   // 1024 unacked: the peer is gone
	Out o { next_seq_++, now_, now_, false, std::vector<uint8_t>(buf, buf + len) };
	if (connected_) put(T_DATA, o.seq, o.data.data(), o.data.size());
	else o.sent = o.first = 0;                        // sent once the peer answers
	out_.push_back(o);
}

void RfuLink::on_ack(uint16_t ack)
{
	while (!out_.empty() && diff(out_.front().seq, ack) <= 0)
	{
		// round trip from packets acked on their first sending only
		const Out &o = out_.front();
		if (!o.resent && o.first)
		{
			uint32_t r = (uint32_t)(now_ - o.first);
			rtt_ = rtt_ ? rtt_ - (rtt_ + 4) / 8 + r : r * 8;
		}
		out_.pop_front();
	}
}

void RfuLink::tick(uint64_t now_ms, const Deliver &deliver)
{
	now_ = now_ms;
	uint8_t buf[1500];
	int n;
	while ((n = t_->recv(buf, sizeof(buf))) >= 0)
	{
		if ((size_t)n < HDR || memcmp(buf, MAGIC, 4))
		{
			foreign_++;
			// something else talks to us: a lockstep core, or junk
			if (n >= 4 && !connected_) refusal_ = "Netplay: the other player is not using the wireless adapter";
			continue;
		}
		uint8_t type = buf[4];
		uint16_t seq = get16(buf + 5), ack = get16(buf + 7), len = get16(buf + 9);
		if (len > MAX_PAYLOAD || HDR + len > (size_t)n || type > T_ACK) continue;
		if (type == T_HELLO && (len < 1 || buf[HDR] != VERSION))
		{
			refusal_ = "Netplay: different netplay version";
			continue;
		}
		if (host_ && !locked_)
		{
			t_->lock_peer();   // from now on only this player
			locked_ = true;
		}
		last_rx_ = now_ms;
		received_++;
		if (!connected_)
		{
			connected_ = true;
			refusal_ = nullptr;
			put(T_HELLO, 0, &VERSION, 1);   // so the other side connects too
			for (Out &o : out_) o.sent = 0;
		}
		else if (type == T_HELLO) put(T_HELLO, 0, &VERSION, 1);   // it has not heard us yet
		on_ack(ack);
		if (type != T_DATA) continue;

		int16_t d = diff(seq, expect_);
		if (d < 0) { ack_due_ = true; continue; }    // a resend we already have
		if (d >= (int16_t)WINDOW) continue;            // far ahead: dropped, it is resent
		if (d > 0)
		{
			early_[seq] = std::vector<uint8_t>(buf + HDR, buf + HDR + len);
			ack_due_ = true;
			continue;
		}
		deliver(buf + HDR, len);
		expect_++;
		for (auto it = early_.find(expect_); it != early_.end(); it = early_.find(expect_))
		{
			deliver(it->second.data(), it->second.size());
			early_.erase(it);
			expect_++;
		}
		ack_due_ = true;
	}

	if (!connected_)
	{
		if (!last_hello_ || now_ms - last_hello_ >= HELLO_MS)
		{
			last_hello_ = now_ms;
			put(T_HELLO, 0, &VERSION, 1);
		}
		return;
	}

	// the other side silent for 10 s: resend once a second, not every 100 ms
	uint64_t resend = lost(now_ms) ? 1000 : RESEND_MS;
	for (Out &o : out_)
		if (!o.sent || now_ms - o.sent >= resend)
		{
			if (o.sent) { resent_++; o.resent = true; }
			if (!o.first) o.first = now_ms;
			o.sent = now_ms;
			put(T_DATA, o.seq, o.data.data(), o.data.size());
		}
	if (ack_due_ || now_ms - last_ack_ >= KEEPALIVE_MS) put(T_ACK, 0, nullptr, 0);
}
