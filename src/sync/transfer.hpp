// transfer.hpp: file-transfer compression (hf_sync/transfer.py). Each file travels compressed with the
// smallest of none / zlib / lzma, or not at all when that does not help; the receiver decompresses and
// verifies the file's hash. A Python sender uses all three (the "methods" HELLO field is advisory), so the
// receiver must handle lzma — hence liblzma (raw LZMA2, preset 6, to match Python's FORMAT_RAW filter).
//
// The compressed bytes need not match Python's byte-for-byte: correctness is the file hash after
// decompression; the payload hash (of the compressed bytes) only names a resumable transfer, and each
// station recompresses deterministically.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "sha256.hpp"

#include <lzma.h>
#include <zlib.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hfsync {

inline const char *METHODS[3] = {"none", "zlib", "lzma"};

inline std::string zlib_compress(const std::string &in)
{
	uLongf cap = ::compressBound(uLong(in.size()));
	std::string out(cap, '\0');
	if (::compress2(reinterpret_cast<Bytef *>(&out[0]), &cap, reinterpret_cast<const Bytef *>(in.data()), uLong(in.size()), 9) != Z_OK) return "";
	out.resize(cap);
	return out;
}
inline bool zlib_decompress(const std::string &in, size_t size, std::string &out)
{
	out.assign(size, '\0');
	uLongf outlen = uLongf(size);
	if (::uncompress(size ? reinterpret_cast<Bytef *>(&out[0]) : nullptr, &outlen, reinterpret_cast<const Bytef *>(in.data()), uLong(in.size())) != Z_OK) return false;
	out.resize(outlen);
	return true;
}

inline std::string lzma_compress(const std::string &in)
{
	lzma_options_lzma opt;
	if (lzma_lzma_preset(&opt, 6)) return "";
	lzma_filter filters[2] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
	size_t cap = in.size() + in.size() / 2 + 256;
	std::string out(cap, '\0');
	size_t pos = 0;
	if (lzma_raw_buffer_encode(filters, nullptr, reinterpret_cast<const uint8_t *>(in.data()), in.size(),
	                           reinterpret_cast<uint8_t *>(&out[0]), &pos, cap) != LZMA_OK) return "";
	out.resize(pos);
	return out;
}
inline bool lzma_decompress(const std::string &in, size_t size, std::string &out)
{
	lzma_options_lzma opt;
	if (lzma_lzma_preset(&opt, 6)) return false;
	lzma_filter filters[2] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
	out.assign(size, '\0');
	size_t inpos = 0, outpos = 0;
	const lzma_ret r = lzma_raw_buffer_decode(filters, nullptr, reinterpret_cast<const uint8_t *>(in.data()), &inpos, in.size(),
	                                          reinterpret_cast<uint8_t *>(size ? &out[0] : nullptr), &outpos, size);
	if (r != LZMA_OK && r != LZMA_STREAM_END && r != LZMA_BUF_ERROR) return false;
	out.resize(outpos);
	return true;
}

// The smallest of the allowed methods; "none" when nothing helps.
inline void compress(const std::string &data, const std::vector<std::string> &allowed, std::string &method, std::string &payload)
{
	auto has = [&](const char *m) { for (const auto &x : allowed) if (x == m) return true; return false; };
	method = "none";
	payload = data;
	if (has("zlib") && !data.empty()) { std::string z = zlib_compress(data); if (!z.empty() && z.size() < payload.size()) { method = "zlib"; payload = z; } }
	if (has("lzma") && data.size() > 256) { std::string x = lzma_compress(data); if (!x.empty() && x.size() < payload.size()) { method = "lzma"; payload = x; } }
}

inline bool decompress(const std::string &method, const std::string &data, size_t size, std::string &out)
{
	if (method == "none") { out = data; return out.size() == size; }
	if (method == "zlib") return zlib_decompress(data, size, out);
	if (method == "lzma") return lzma_decompress(data, size, out);
	return false;
}

// Decompress something of unknown size (a delta), growing the output as it comes, up to `limit` bytes: false
// when it is bad or larger. (decompress() needs the exact size and allocates it up front.)
inline bool decompress_upto(const std::string &method, const std::string &data, size_t limit, std::string &out)
{
	out.clear();
	if (method == "none") { if (data.size() > limit) return false; out = data; return true; }
	if (method == "zlib") {
		z_stream z{};
		if (::inflateInit(&z) != Z_OK) return false;
		z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
		z.avail_in = uInt(data.size());
		char buf[1 << 16];
		int r;
		do {
			z.next_out = reinterpret_cast<Bytef *>(buf);
			z.avail_out = sizeof buf;
			r = ::inflate(&z, Z_NO_FLUSH);
			if (r != Z_OK && r != Z_STREAM_END) { ::inflateEnd(&z); return false; }
			out.append(buf, sizeof buf - z.avail_out);
			if (out.size() > limit) { ::inflateEnd(&z); return false; }
		} while (r != Z_STREAM_END && (z.avail_in > 0 || z.avail_out == 0));
		::inflateEnd(&z);
		return r == Z_STREAM_END;
	}
	if (method == "lzma") {
		lzma_options_lzma opt;
		if (lzma_lzma_preset(&opt, 6)) return false;
		lzma_filter filters[2] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
		lzma_stream st = LZMA_STREAM_INIT;
		if (lzma_raw_decoder(&st, filters) != LZMA_OK) return false;
		st.next_in = reinterpret_cast<const uint8_t *>(data.data());
		st.avail_in = data.size();
		uint8_t buf[1 << 16];
		lzma_ret r;
		do {
			st.next_out = buf;
			st.avail_out = sizeof buf;
			r = lzma_code(&st, st.avail_in ? LZMA_RUN : LZMA_FINISH);
			if (r != LZMA_OK && r != LZMA_STREAM_END) { lzma_end(&st); return false; }
			out.append(reinterpret_cast<char *>(buf), sizeof buf - st.avail_out);
			if (out.size() > limit) { lzma_end(&st); return false; }
		} while (r != LZMA_STREAM_END && (st.avail_in > 0 || st.avail_out == 0));
		lzma_end(&st);
		return true;   // a raw LZMA2 stream: its end marker gives STREAM_END; input used up is the end too
	}
	return false;
}

struct Outgoing {
	int op = 0;
	std::string path, hash;
	int64_t size = 0;
	double mtime = 0;
	std::string method, payload, payload_hash;

	static Outgoing make(int op, const std::string &path, const std::string &data, double mtime, const std::vector<std::string> &allowed)
	{
		Outgoing o;
		o.op = op;
		o.path = path;
		o.hash = data_hash(data);
		o.size = int64_t(data.size());
		o.mtime = mtime;
		compress(data, allowed, o.method, o.payload);
		o.payload_hash = data_hash(o.payload);
		return o;
	}
};

}  // namespace hfsync
