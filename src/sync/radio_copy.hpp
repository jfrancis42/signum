// radio_copy.hpp: a radio-sized copy of a photo held back by the sync checks (checks.hpp): decoded, turned
// upright (EXIF orientation), scaled down to a longest side of 320-1280 px, and written as a new JPEG or WebP with
// NO metadata at all (a phone photo carries the exact GPS position; on a readable amateur link that is a privacy
// issue). The original is never changed. Inputs: JPEG, PNG, WebP, HEIC (each as built).
//
// Built only with ./configure --enable-images (libjpeg; libpng, libwebp and libheif when found). Without it the
// functions say so and the sync offers no copies.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <string>

namespace hfsync {

struct RadioCopy {
	bool ok = false;
	std::string err;                 // why not (ok false)
	std::string data;                // the encoded copy
	std::string fmt;                 // "jpeg" / "webp"
	int w = 0, h = 0;                // the copy's size in pixels
	int src_w = 0, src_h = 0;        // the original's (upright)
};

// What this build reads ("" = no image support): "jpeg,png,webp,heic" (as built); and writes: "jpeg[,webp]".
std::string radio_copy_inputs();
std::string radio_copy_outputs();
// Whether a copy can be made of this file (by its extension and the decoders built).
bool radio_copy_can(const std::string &path);
// The copy's name beside the original: dir/IMG_1234.HEIC -> dir/IMG_1234.radio.jpg
std::string radio_copy_name(const std::string &path, const std::string &fmt);
// Make the copy from the file's bytes: longest side `longest` px (never enlarged), fmt "jpeg" or "webp",
// quality 1-100.
RadioCopy make_radio_copy(const std::string &file_bytes, int longest, const std::string &fmt, int quality);

}  // namespace hfsync
