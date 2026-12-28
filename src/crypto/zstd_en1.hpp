// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// zstd_en1.hpp: Signum's compression between two Signums (method zen1: zstd with the English dictionary en1, a 1 MB
// window), one stream per direction. Used by the on-air link layer (link_crypto.hpp) and by the payload encryption over
// the other modems (payload_channel.hpp). Header-only; libzstd is linked in every build.
#pragma once
#include <zstd.h>

#include <string>

#include "dict_en1.hpp"
#include "noise.hpp"

namespace signum::crypto {

constexpr int kZstdLevel = 19;           // the best ratio (20-22 gain nothing here)
constexpr int kZstdWindowLog = 20;       // part of method zen1: a 1 MB window (the receiver takes no more)

// zstd with the dictionary en1, one stream per direction; reset() starts a new context on both ends
// (after a record that did not shrink and went raw).
class Zstd {
public:
	Zstd()
	{
		cd_ = ZSTD_createCDict(kDictEn1, kDictEn1Size, kZstdLevel);
		dd_ = ZSTD_createDDict(kDictEn1, kDictEn1Size);
		c_ = ZSTD_createCCtx(); d_ = ZSTD_createDCtx();
		reset_c(); reset_d();
	}
	~Zstd() { ZSTD_freeCCtx(c_); ZSTD_freeDCtx(d_); ZSTD_freeCDict(cd_); ZSTD_freeDDict(dd_); }
	bool ok() const { return cd_ && dd_ && c_ && d_; }
	void reset_c()
	{
		ZSTD_CCtx_reset(c_, ZSTD_reset_session_and_parameters);
		ZSTD_CCtx_refCDict(c_, cd_);
		ZSTD_CCtx_setParameter(c_, ZSTD_c_windowLog, kZstdWindowLog);
		ZSTD_CCtx_setParameter(c_, ZSTD_c_checksumFlag, 0);
		ZSTD_CCtx_setParameter(c_, ZSTD_c_contentSizeFlag, 0);
		ZSTD_CCtx_setParameter(c_, ZSTD_c_dictIDFlag, 0);
	}
	void reset_d()
	{
		ZSTD_DCtx_reset(d_, ZSTD_reset_session_and_parameters);
		ZSTD_DCtx_refDDict(d_, dd_);
		ZSTD_DCtx_setParameter(d_, ZSTD_d_windowLogMax, kZstdWindowLog);
	}
	bool comp(const std::string &in, Bytes &out)
	{
		out.assign(ZSTD_compressBound(in.size()) + 32, 0);
		ZSTD_inBuffer ib{in.data(), in.size(), 0};
		ZSTD_outBuffer ob{out.data(), out.size(), 0};
		size_t r;
		do { r = ZSTD_compressStream2(c_, &ob, &ib, ZSTD_e_flush); if (ZSTD_isError(r)) return false; } while (r != 0);
		out.resize(ob.pos);
		return true;
	}
	// false: not valid, or more than `max` bytes out
	bool decomp(const uint8_t *p, size_t n, std::string &out, size_t max)
	{
		out.clear();
		ZSTD_inBuffer ib{p, n, 0};
		char buf[4096];
		while (ib.pos < ib.size) {
			ZSTD_outBuffer ob{buf, sizeof buf, 0};
			const size_t r = ZSTD_decompressStream(d_, &ob, &ib);
			if (ZSTD_isError(r)) return false;
			out.append(buf, ob.pos);
			if (out.size() > max) return false;
			if (ob.pos == 0 && ib.pos < ib.size && r == 0) return false;
		}
		for (;;) {                                     // whatever the flush left inside
			ZSTD_outBuffer ob{buf, sizeof buf, 0};
			const size_t r = ZSTD_decompressStream(d_, &ob, &ib);
			if (ZSTD_isError(r)) return false;
			out.append(buf, ob.pos);
			if (out.size() > max) return false;
			if (ob.pos < sizeof buf) break;
		}
		return true;
	}

private:
	ZSTD_CDict *cd_ = nullptr;
	ZSTD_DDict *dd_ = nullptr;
	ZSTD_CCtx *c_ = nullptr;
	ZSTD_DCtx *d_ = nullptr;
};

}  // namespace signum::crypto
