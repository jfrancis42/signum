// own_rigctld.hpp: Signum runs and supervises its OWN Hamlib rigctld, so a radio set up for Signum needs no
// separate rigctld service of its own for Pat's frequency control (QSY) and the front-panel frequency readout.
//
// This is model-agnostic: ANY radio Hamlib supports (`rigctl -l` for the model number), not only the radios
// Signum has a set-up for. A radio's Signum settings (radio-NAME.conf) carry
//
//     own-rigctld = MODEL[:DEVICE[:BAUD[:CONF]]]
//
// and Signum forks `rigctld -m MODEL [-r DEVICE] [-s BAUD] -T 127.0.0.1 -t PORT [--set-conf=CONF]`, points the
// station's --ptt rig: / --rig-freq at 127.0.0.1:PORT, and keeps the process alive for as long as Signum runs.
// CONF is Hamlib's --set-conf string (e.g. `serial_handshake=None`, `civaddr=0x94`, `ptt_type=RTS`): the part
// after the third colon, verbatim. DEVICE (a /dev/serial/by-id/ path) and BAUD hold no colon, so the split is
// unambiguous.
//
// Keying stays on the proven path (--ptt rts:/civ:/dtr:); this rigctld does CAT frequency only, so it can share
// the one serial port a single-port radio (an FT-817/FT-891 Digirig, an IC-7300's USB) uses for keying: the
// keying open sits at speed B0, where a USB serial chip keeps the rate rigctld set (src/util/serial_safe.hpp).
//
// Lifecycle: the child is put in its own process group and asks the kernel to SIGTERM it if Signum dies
// (PR_SET_PDEATHSIG), so a crash leaves no rigctld holding the port; a supervisor thread restarts it (with a
// short backoff) if it exits while Signum still wants it; stop() SIGTERMs then SIGKILLs the group and reaps it.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "../training.hpp"   // (the no-radio guard: never opened in training)

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace radio {

class OwnRigctld {
public:
	~OwnRigctld() { stop(); }

	// Parse a spec without starting (for validation / messages). False when there is no model number.
	static bool parse(const std::string &spec, int &model, std::string &device, int &baud, std::string &conf)
	{
		model = 0; baud = 0; device.clear(); conf.clear();
		// MODEL:DEVICE:BAUD:CONF -- at most three splits; CONF (which may itself hold ':') is the remainder.
		size_t c1 = spec.find(':');
		const std::string m = spec.substr(0, c1);
		model = std::atoi(m.c_str());
		if (model <= 0) return false;
		if (c1 == std::string::npos) return true;
		size_t c2 = spec.find(':', c1 + 1);
		device = spec.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - (c1 + 1));
		if (c2 == std::string::npos) return true;
		size_t c3 = spec.find(':', c2 + 1);
		const std::string b = spec.substr(c2 + 1, c3 == std::string::npos ? std::string::npos : c3 - (c2 + 1));
		baud = b.empty() ? 0 : std::atoi(b.c_str());
		if (c3 != std::string::npos) conf = spec.substr(c3 + 1);
		return true;
	}

	// Start supervising. port is the rigctld TCP port (4532, Hamlib's default). False (with why) if the spec
	// has no model. A non-empty why on true is a non-fatal note.
	bool start(const std::string &spec, int port, std::string &why)
	{
		if (signum::training::no_radio("rigctld (--own-rigctld)")) { why = "training: no radio"; return false; }
		if (!parse(spec, model_, device_, baud_, conf_)) { why = "own-rigctld: no model number in \"" + spec + "\""; return false; }
		port_ = port > 0 ? port : 4532;
		// Something already listening there (another rigctld, a second Signum): Linux lets a second rigctld bind the
		// same port too (SO_REUSEPORT), and connections are then shared out between the two, so Pat's QSY, the
		// frequency readout and a "--ptt rig:" could reach the OTHER radio (bench 2026-12-15: an IC-7300 station's
		// own rigctld and an FT-817 station's both on 4532). Refuse instead.
		if (port_listening(port_)) {
			why = "own-rigctld: something is already listening on 127.0.0.1:" + std::to_string(port_) +
			      " (another rigctld or another Signum with --own-rigctld); two rigctlds on one port would mix up the radios";
			busy_ = true;
			return false;
		}
		run_ = true;
		if (!spawn()) { why = "own-rigctld: could not fork rigctld"; run_ = false; return false; }
		th_ = std::thread([this] { supervise(); });
		why.clear();
		return true;
	}

	void stop()
	{
		run_ = false;
		if (th_.joinable()) th_.join();
		kill_child();
	}

	bool port_busy() const { return busy_; }

	// True when a TCP connection to 127.0.0.1:port is accepted.
	static bool port_listening(int port)
	{
		const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) return false;
		sockaddr_in sa{}; sa.sin_family = AF_INET; sa.sin_port = htons(uint16_t(port)); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		const bool ok = ::connect(fd, reinterpret_cast<sockaddr *>(&sa), sizeof sa) == 0;
		::close(fd);
		return ok;
	}

	// For the start-up message: how Signum launched it.
	std::string describe() const
	{
		std::string s = "model " + std::to_string(model_);
		if (!device_.empty()) s += ", " + device_;
		if (baud_ > 0) s += " at " + std::to_string(baud_) + " bps";
		s += ", CAT frequency on 127.0.0.1:" + std::to_string(port_);
		return s;
	}

private:
	int model_ = 0, baud_ = 0, port_ = 4532;
	bool busy_ = false;
	std::string device_, conf_;
	pid_t pid_ = -1;
	std::atomic<bool> run_{false};
	std::thread th_;
	std::mutex m_;

	bool spawn()
	{
		std::vector<std::string> a = {"rigctld", "-m", std::to_string(model_), "-T", "127.0.0.1", "-t", std::to_string(port_)};
		if (!device_.empty()) { a.push_back("-r"); a.push_back(device_); }
		if (baud_ > 0) { a.push_back("-s"); a.push_back(std::to_string(baud_)); }
		if (!conf_.empty()) a.push_back("--set-conf=" + conf_);
		const pid_t pid = ::fork();
		if (pid < 0) return false;
		if (pid == 0) {
			::setpgid(0, 0);
			::prctl(PR_SET_PDEATHSIG, SIGTERM);          // dies with us (a crashed station leaves no rigctld holding the port)
			int dn = ::open("/dev/null", O_RDWR); if (dn >= 0) { ::dup2(dn, 0); ::dup2(dn, 1); ::dup2(dn, 2); }
			std::vector<char *> av; for (auto &s : a) av.push_back(const_cast<char *>(s.c_str())); av.push_back(nullptr);
			::execvp("rigctld", av.data());
			::_exit(127);
		}
		std::lock_guard<std::mutex> g(m_);
		pid_ = pid;
		return true;
	}

	void supervise()
	{
		long restarts = 0;
		while (run_) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			pid_t pid;
			{ std::lock_guard<std::mutex> g(m_); pid = pid_; }
			if (pid <= 0) continue;
			if (::waitpid(pid, nullptr, WNOHANG) != pid) continue;     // still running
			{ std::lock_guard<std::mutex> g(m_); pid_ = -1; }
			if (!run_) break;
			std::this_thread::sleep_for(std::chrono::seconds(2));      // backoff
			if (!run_) break;
			if (restarts++ % 10 == 0)
				std::fprintf(stderr, "[rig] own rigctld exited (model, device, baud, or :%d already in use?): restarting (%ld)\n", port_, restarts);
			spawn();
		}
	}

	void kill_child()
	{
		std::lock_guard<std::mutex> g(m_);
		if (pid_ <= 0) return;
		::kill(-pid_, SIGTERM);                                       // the whole group
		for (int i = 0; i < 20 && ::waitpid(pid_, nullptr, WNOHANG) == 0; i++) ::usleep(50000);
		::kill(-pid_, SIGKILL);
		for (int i = 0; i < 40 && ::waitpid(pid_, nullptr, WNOHANG) == 0; i++) ::usleep(50000);
		pid_ = -1;
	}
};

}  // namespace radio
