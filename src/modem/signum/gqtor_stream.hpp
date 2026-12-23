// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_stream.hpp: the byte stream a GQTor link carries, as records, so that text is compressed.
//
// The ARQ moves an ordered, reliable byte stream. On it the sender writes RECORDS: a 2-byte header (bit 15
// set = a deflate segment, low 15 bits = the payload length), then the payload. A deflate segment is the
// next piece of ONE deflate stream that lasts the whole link (so later text is compressed against earlier
// text), ended with a sync flush so the receiver can inflate everything sent so far. Text shorter than
// kMinDeflate goes as a raw record: a sync flush costs ~5 bytes, so a typed line would grow, not shrink.
// The receiver inflates as the bytes arrive, so a long paste is delivered progressively, not record by record.
//
// English text from a paste shrinks to ~40-45% (deflate level 9); a link that carries already-compressed
// data (a B2F message is LZH) gains nothing and loses ~0.1% to the record headers.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <zlib.h>

#include "knobs.hpp"

namespace signum::gqtor {

class TextTx {
public:
	static constexpr size_t kMinDeflate = 48;      // shorter text goes raw (a flush costs ~5 bytes)
	static constexpr size_t kMaxPlain = 12000;     // plain bytes per record (keeps every record under 32 KB)
	TextTx() { init(); }
	~TextTx() { if (ok_) deflateEnd(&z_); }
	TextTx(const TextTx &) = delete;
	TextTx &operator=(const TextTx &) = delete;
	void reset() { if (ok_) deflateEnd(&z_); init(); }
	// Turn `plain` into records appended to `out`. Returns the number of plain bytes taken (all of them).
	size_t pack(const std::string &plain, std::string &out)
	{
		size_t at = 0;
		while (at < plain.size()) {
			const size_t n = std::min(kMaxPlain, plain.size() - at);
			const std::string piece = plain.substr(at, n);
			std::string body;
			bool deflated = false;
			if (ok_ && n >= kMinDeflate) {
				body.resize(deflateBound(&z_, uLong(n)) + 64);
				z_.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(piece.data()));
				z_.avail_in = uInt(n);
				z_.next_out = reinterpret_cast<Bytef *>(&body[0]);
				z_.avail_out = uInt(body.size());
				// GQTOR_DEFL_FIXED=<bytes> (2026-12-22, 200 since measured: the first characters print 9 s sooner at MF3, 40 s at MF2, cpm unchanged; sender only, plain deflate any receiver reads): the
				// first <bytes> of a record go in a fixed-code block. A dynamic block's code tables (~60-100 bytes) come before
				// its first character, so nothing printed until they were through: about 2 minutes at MF2, 15 s at MF3.
				const size_t fx = fixed_first();
				if (fx > 0 && n > fx + kMinDeflate) {
					z_.avail_in = 0;                       // (deflateParams flushes pending input first: there is none)
					bool good = deflateParams(&z_, 9, Z_FIXED) == Z_OK;
					z_.avail_in = uInt(fx);
					good = good && deflate(&z_, Z_NO_FLUSH) == Z_OK && z_.avail_in == 0;
					good = good && deflateParams(&z_, 9, Z_DEFAULT_STRATEGY) == Z_OK;   // (compresses the fixed part, Z_BLOCK)
					if (!good) ok_ = false;
					z_.avail_in = uInt(n - fx);
				}
				if (ok_ && deflate(&z_, Z_SYNC_FLUSH) == Z_OK && z_.avail_in == 0) {
					body.resize(body.size() - z_.avail_out);
					deflated = true;
				} else {                                // should not happen; never send a broken segment
					ok_ = false;
				}
			}
			if (!deflated) body = piece;
			const uint16_t h = uint16_t((deflated ? 0x8000 : 0) | (body.size() & 0x7fff));
			out += char(h >> 8);
			out += char(h & 0xff);
			out += body;
			plain_in_ += n; wire_out_ += body.size() + 2;
			at += n;
		}
		return at;
	}
	static size_t fixed_first() { static const size_t v = [] { const char *e = SIGNUM_KNOB("GQTOR_DEFL_FIXED"); return !e ? size_t(200) : std::atoi(e) > 0 ? size_t(std::atoi(e)) : size_t(0); }(); return v; }
	uint64_t plain_in() const { return plain_in_; }
	uint64_t wire_out() const { return wire_out_; }

private:
	void init()
	{
		z_ = z_stream{};
		ok_ = deflateInit2(&z_, 9, Z_DEFLATED, 15, 9, Z_DEFAULT_STRATEGY) == Z_OK;
		plain_in_ = wire_out_ = 0;
	}
	z_stream z_{};
	bool ok_ = false;
	uint64_t plain_in_ = 0, wire_out_ = 0;
};

class TextRx {
public:
	TextRx() { init(); }
	~TextRx() { if (ok_) inflateEnd(&z_); }
	TextRx(const TextRx &) = delete;
	TextRx &operator=(const TextRx &) = delete;
	void reset() { if (ok_) inflateEnd(&z_); init(); }
	// In-order stream bytes in; the text they complete out. A corrupt deflate segment (it cannot happen
	// through the CRC-checked ARQ unless the two ends disagree on the format) is passed through raw rather
	// than dropped, so the operator sees that something is wrong.
	std::string feed(const std::string &in)
	{
		std::string out;
		for (size_t i = 0; i < in.size();) {
			if (hdr_n_ < 2) {
				hdr_[hdr_n_++] = uint8_t(in[i++]);
				if (hdr_n_ == 2) { const uint16_t h = uint16_t((hdr_[0] << 8) | hdr_[1]); deflated_ = (h & 0x8000) != 0; left_ = h & 0x7fff; if (left_ == 0) hdr_n_ = 0; }
				continue;
			}
			const size_t n = std::min(left_, in.size() - i);
			if (!deflated_ || !ok_) out.append(in, i, n);
			else {
				z_.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data() + i));
				z_.avail_in = uInt(n);
				char buf[16384];
				do {
					z_.next_out = reinterpret_cast<Bytef *>(buf);
					z_.avail_out = sizeof buf;
					const int r = inflate(&z_, Z_SYNC_FLUSH);
					out.append(buf, sizeof buf - z_.avail_out);
					if (r != Z_OK && r != Z_BUF_ERROR) { ok_ = false; out += "\r[GQTor: the compressed text could not be read]\r"; break; }
				} while (z_.avail_out == 0);
			}
			i += n; left_ -= n;
			if (left_ == 0) hdr_n_ = 0;
		}
		return out;
	}

private:
	void init()
	{
		z_ = z_stream{};
		ok_ = inflateInit2(&z_, 15) == Z_OK;
		hdr_n_ = 0; left_ = 0; deflated_ = false;
	}
	z_stream z_{};
	bool ok_ = false;
	uint8_t hdr_[2] = {0, 0};
	int hdr_n_ = 0;
	size_t left_ = 0;
	bool deflated_ = false;
};

}  // namespace signum::gqtor
