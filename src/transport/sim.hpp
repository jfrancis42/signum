// sim.hpp: training mode's simulated transports (docs/md/training.md). A TCP link between two training stations
// is presented as "HF", "VHF packet" or "VARA FM" (address-book kinds sim-hf, sim-vhf, sim-vara-fm), and shaped
// like one: the call takes the transport's set-up time, data goes at its speed, each burst arrives after its
// latency, all scaled by the speed dial (instant: none, fast: 20x, real: 1x; training.hpp). The routing, the ETAs
// and the displays see the simulated kind and its measured speed, exactly as they would see the real transport.
//
// SimAdapter wraps the station's TcpAdapter (it owns it): calls of a simulated kind go out as internet calls and
// come back wrapped; incoming internet links are wrapped as the simulated kind the address book gives for the
// caller (training topologies are symmetric). The instructor's controls are here too: the station dark (no call
// in or out) and one link down.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"
#include "../training.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <deque>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace signum::transport {

class SimLink : public Link {
public:
	SimLink(std::shared_ptr<Link> inner, const training::Profile *p, double factor, bool caller)
	    : in_(std::move(inner)), p_(p), factor_(factor), caller_(caller), sh_(p ? training::shape_for(*p, factor) : training::Shape{})
	{
		t0_ = mono_now();
	}
	View view() const override
	{
		View v = in_->view();
		// the caller's call takes the set-up time of the simulated transport (the far end answers at once: it has
		// nothing to send before the caller's first bytes, which wait for this)
		if (v.state == State::CONNECTED && caller_ && mono_now() < t0_ + sh_.setup_s) v.state = State::CALLING;
		v.tx_pending += pending();
		return v;
	}
	void send(const std::string &b) override { if (!dead_) { q_ += b; ntx_ += int64_t(b.size()); } }
	std::string take_rx() override
	{
		std::string r = in_->take_rx();
		nrx_ += int64_t(r.size());
		return r;
	}
	void disconnect() override { want_disc_ = true; pump(mono_now()); }
	void abort() override { dead_ = true; q_.clear(); sched_.clear(); in_->abort(); }
	void cut(const std::string &why) { why_ = why; abort(); }   // (the instructor's controls: an ended link with a reason)
	Info info() const override
	{
		Info i = in_->info();
		if (p_) {
			i.transport = p_->kind;
			i.detail = std::string(p_->label) + ", " + training::mode().speed + (factor_ > 0 ? " (x" + num(factor_, 0) + ")" : " (no delays)");
			i.rf = true;          // what the routing treats it as (it is the internet underneath: training only)
		}
		return i;
	}
	// moves what may go now through the shaped channel, and what has arrived (its latency over) onto the TCP link
	void pump(double now)
	{
		if (dead_) return;
		const View iv = in_->view();
		if (iv.state == State::CONNECTED && (!caller_ || now >= t0_ + sh_.setup_s)) {
			if (t_up_ == 0) t_up_ = now;
			for (;;) {
				double at = 0;
				const size_t n = clk_.admit(sh_, now, q_.size(), at);
				if (n == 0) break;
				sched_.push_back({at, q_.substr(0, n)});
				q_.erase(0, n);
			}
			while (!sched_.empty() && sched_.front().at <= now) { in_->send(sched_.front().bytes); sched_.pop_front(); }
		}
		if (want_disc_ && !disc_sent_ && pending() == 0) { disc_sent_ = true; in_->disconnect(); }
		if (iv.state == State::STANDBY && why_.empty()) why_ = in_->why();
	}
	bool finished() const { return dead_ || (in_->view().state == State::STANDBY && pending() == 0); }
	std::string remote() const { return in_->view().remote; }
	const training::Shape &shape() const { return sh_; }

private:
	struct Burst { double at; std::string bytes; };
	std::shared_ptr<Link> in_;
	const training::Profile *p_;
	double factor_;
	bool caller_;
	training::Shape sh_;
	training::Clock clk_;
	std::string q_;
	std::deque<Burst> sched_;
	double t0_ = 0;
	bool want_disc_ = false, disc_sent_ = false, dead_ = false;
	size_t pending() const { size_t n = q_.size(); for (const auto &b : sched_) n += b.bytes.size(); return n; }
};

class SimAdapter : public Adapter {
public:
	SimAdapter(std::unique_ptr<Adapter> tcp, const AddressBook *book) : tcp_(std::move(tcp)), book_(book) {}
	std::function<void(const std::string &)> log;

	// the instructor's controls (training_dark, training_link)
	bool dark = false;                        // no call out, none answered
	std::set<std::string> down;               // peers (base calls) whose simulated link is down

	std::string name() const override { return "training"; }
	bool serves(const std::string &kind) const override { return kind == "internet" || training::sim_kind(kind); }
	bool rf(const std::string &kind) const override { return training::sim_kind(kind); }
	double prior_rate(const std::string &kind) const override
	{
		const training::Profile *p = training::profile(kind);
		if (!p) return tcp_->prior_rate(kind);
		const double f = training::mode().factor;
		return f > 0 ? p->bps * f : 1e6;
	}
	void pump(double now) override
	{
		tcp_->pump(now);
		for (auto &l : live_) {
			// the instructor's controls take effect on links already up too: the station goes dark, the link fails
			if ((dark || down.count(base_call(l->remote()))) && !l->finished()) { if (log) log("TRAINING: the link with " + l->remote() + " is cut (the instructor's control)"); l->cut("cut by the instructor (training)"); }
			l->pump(now);
		}
		live_.erase(std::remove_if(live_.begin(), live_.end(), [](const std::shared_ptr<SimLink> &l) { return l->finished(); }), live_.end());
	}
	std::shared_ptr<Link> call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err) override
	{
		if (dark) { err = "TRAINING: this station is dark (the instructor's control): no calls"; return nullptr; }
		if (down.count(base_call(peer))) { err = "TRAINING: the simulated link to " + base_call(peer) + " is down (the instructor's control)"; return nullptr; }
		const training::Profile *p = training::profile(kind);
		if (p) {
			unsigned mask = 0xFFFFFFu;
			double fail = 0;
			for (const Address &a : book_->for_call(peer))
				if (a.kind == kind && a.addr == addr) for (const std::string &o : words(a.opts)) {
					if (o.compare(0, 6, "hours=") == 0) training::parse_hours(o.substr(6), mask);
					else if (o.compare(0, 5, "fail=") == 0) fail = std::atof(o.c_str() + 5);   // a share of calls that find no answer (poor conditions)
				}
			const std::time_t t = std::time(nullptr);
			std::tm u{};
			gmtime_r(&t, &u);
			if (!(mask & (1u << u.tm_hour))) { err = std::string("no answer: the simulated ") + p->label + " link is closed at " + std::to_string(u.tm_hour) + " UTC (its good hours)"; return nullptr; }
			rnd_ = rnd_ * 6364136223846793005ull + 1442695040888963407ull;
			if (fail > 0 && double(rnd_ >> 11) / 9007199254740992.0 < fail) { err = std::string("no answer: the simulated ") + p->label + " link failed (poor conditions, fail=" + num(fail, 2) + ")"; return nullptr; }
		}
		auto l = tcp_->call(peer, "internet", addr, err);
		if (!l || !p) return l;
		auto s = std::make_shared<SimLink>(l, p, training::mode().factor, true);
		live_.push_back(s);
		return s;
	}
	void set_listen(bool on) override { tcp_->set_listen(on); }
	std::shared_ptr<Link> take_incoming() override
	{
		while (auto l = tcp_->take_incoming()) {
			const std::string who = base_call(l->view().remote);
			if (dark || down.count(who)) {
				if (log) log("TRAINING: a call from " + who + " not answered: " + (dark ? "this station is dark" : "the simulated link is down"));
				l->abort();
				continue;
			}
			const training::Profile *p = nullptr;
			for (const Address &a : book_->for_call(who)) if ((p = training::profile(a.kind))) break;
			if (!p) return l;            // listed as internet (or not listed): a plain internet link
			auto s = std::make_shared<SimLink>(l, p, training::mode().factor, false);
			live_.push_back(s);
			return s;
		}
		return nullptr;
	}
	std::string status_json() const override
	{
		std::string d = "[";
		bool f = true;
		for (const std::string &x : down) { d += (f ? "" : ",") + jsonm::quote(x); f = false; }
		return "{\"name\":\"training\",\"dark\":" + std::string(dark ? "true" : "false") + ",\"down\":" + d + "],\"speed\":" + jsonm::quote(training::mode().speed) +
		       ",\"tcp\":" + tcp_->status_json() + "}";
	}
	Adapter *tcp() { return tcp_.get(); }
	void panel(ModemPanel &p, double now) const override;   // (modem_panel.cpp)
	std::shared_ptr<Link> panel_link() const override
	{
		for (auto &l : live_) if (!l->finished()) return l;
		return tcp_->panel_link();
	}

private:
	std::unique_ptr<Adapter> tcp_;
	const AddressBook *book_;
	std::vector<std::shared_ptr<SimLink>> live_;
	uint64_t rnd_ = uint64_t(std::time(nullptr)) ^ 0x9E3779B97F4A7C15ull;
	static std::vector<std::string> words(const std::string &s)
	{
		std::vector<std::string> w;
		size_t i = 0;
		while (i < s.size()) {
			while (i < s.size() && s[i] == ' ') i++;
			size_t j = i;
			while (j < s.size() && s[j] != ' ') j++;
			if (j > i) w.push_back(s.substr(i, j - i));
			i = j;
		}
		return w;
	}
};

}  // namespace signum::transport
