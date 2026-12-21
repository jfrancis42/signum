// radio_copy.cpp: see radio_copy.hpp. Decoders and encoders from the system's libjpeg, libpng, libwebp and
// libheif (./configure --enable-images); every pixel is re-encoded, so nothing of the original's metadata (EXIF,
// GPS, XMP, ICC, maker notes, thumbnails) can reach the copy.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "radio_copy.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifdef SIGNUM_IMAGES
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>
#ifdef SIGNUM_IMG_PNG
#include <png.h>
#endif
#ifdef SIGNUM_IMG_WEBP
#include <webp/decode.h>
#include <webp/encode.h>
#endif
#ifdef SIGNUM_IMG_HEIF
#include <libheif/heif.h>
#endif
#endif

namespace hfsync {

std::string radio_copy_name(const std::string &path, const std::string &fmt)
{
	const size_t slash = path.rfind('/');
	const size_t dot = path.rfind('.');
	const std::string stem = (dot != std::string::npos && (slash == std::string::npos || dot > slash)) ? path.substr(0, dot) : path;
	return stem + ".radio." + (fmt == "webp" ? "webp" : "jpg");
}

#ifndef SIGNUM_IMAGES

std::string radio_copy_inputs() { return ""; }
std::string radio_copy_outputs() { return ""; }
bool radio_copy_can(const std::string &) { return false; }
RadioCopy make_radio_copy(const std::string &, int, const std::string &, int)
{
	RadioCopy r;
	r.err = "this Signum was built without image support (./configure --enable-images)";
	return r;
}

#else

namespace {

std::string ext_of(const std::string &p)
{
	const size_t d = p.rfind('.');
	if (d == std::string::npos || p.find('/', d) != std::string::npos) return "";
	std::string e = p.substr(d + 1);
	for (char &c : e) c = char(std::tolower((unsigned char)c));
	return e;
}

struct Img { int w = 0, h = 0; std::vector<uint8_t> rgb; };   // 8-bit RGB, rows packed

// ---- EXIF orientation (1-8) from a JPEG's APP1 "Exif" segment; 1 when absent
int exif_orientation(const uint8_t *p, size_t n)
{
	if (n < 14 || std::memcmp(p, "Exif\0\0", 6) != 0) return 1;
	const uint8_t *t = p + 6;
	const size_t tn = n - 6;
	const bool le = t[0] == 'I' && t[1] == 'I';
	if (!le && !(t[0] == 'M' && t[1] == 'M')) return 1;
	auto u16 = [&](size_t o) -> unsigned { return o + 2 > tn ? 0u : le ? unsigned(t[o] | t[o + 1] << 8) : unsigned(t[o] << 8 | t[o + 1]); };
	auto u32 = [&](size_t o) -> uint32_t { return o + 4 > tn ? 0u : le ? uint32_t(t[o] | t[o + 1] << 8 | t[o + 2] << 16 | uint32_t(t[o + 3]) << 24) : uint32_t(uint32_t(t[o]) << 24 | t[o + 1] << 16 | t[o + 2] << 8 | t[o + 3]); };
	const uint32_t ifd = u32(4);
	if (ifd + 2 > tn) return 1;
	const unsigned cnt = u16(ifd);
	for (unsigned i = 0; i < cnt && i < 500; i++) {
		const size_t e = ifd + 2 + 12 * size_t(i);
		if (e + 12 > tn) break;
		if (u16(e) == 0x0112) { const unsigned v = u16(e + 8); return v >= 1 && v <= 8 ? int(v) : 1; }
	}
	return 1;
}

// Turn an image upright: EXIF orientation o (1 = as stored).
Img orient(const Img &s, int o)
{
	if (o <= 1 || o > 8) return s;
	Img d;
	const bool swap = o >= 5;
	d.w = swap ? s.h : s.w;
	d.h = swap ? s.w : s.h;
	d.rgb.resize(size_t(d.w) * d.h * 3);
	for (int y = 0; y < d.h; y++)
		for (int x = 0; x < d.w; x++) {
			int sx = 0, sy = 0;   // the stored pixel shown at (x, y)
			switch (o) {
			case 2: sx = s.w - 1 - x; sy = y; break;
			case 3: sx = s.w - 1 - x; sy = s.h - 1 - y; break;
			case 4: sx = x; sy = s.h - 1 - y; break;
			case 5: sx = y; sy = x; break;
			case 6: sx = y; sy = s.h - 1 - x; break;
			case 7: sx = s.w - 1 - y; sy = s.h - 1 - x; break;
			case 8: sx = s.w - 1 - y; sy = x; break;
			}
			std::memcpy(&d.rgb[(size_t(y) * d.w + x) * 3], &s.rgb[(size_t(sy) * s.w + sx) * 3], 3);
		}
	return d;
}

// Area-average downscale (each output pixel the mean of the source area it covers): sharp enough, no aliasing.
Img shrink(const Img &s, int nw, int nh)
{
	if (nw >= s.w && nh >= s.h) return s;
	// one axis at a time: `n` source pixels along the axis become `m`; `lines` lines across it; the pixel at
	// (line, i) is at (line * line_step + i * px_step) * 3 in its buffer
	auto axis = [](const auto &in, int n, int m, int lines, size_t in_line, size_t in_px, size_t out_line, size_t out_px, size_t out_size) {
		std::vector<float> out(out_size * 3, 0.f);
		const double scale = double(n) / m;
		for (int l = 0; l < lines; l++)
			for (int i = 0; i < m; i++) {
				const double a = i * scale, b = (i + 1) * scale;
				double acc[3] = {0, 0, 0}, wsum = 0;
				for (int k = int(a); k < n && k < b; k++) {
					const double wgt = std::min<double>(b, k + 1) - std::max<double>(a, k);
					if (wgt <= 0) continue;
					const size_t si = (size_t(l) * in_line + size_t(k) * in_px) * 3;
					for (int c = 0; c < 3; c++) acc[c] += wgt * in[si + c];
					wsum += wgt;
				}
				const size_t di = (size_t(l) * out_line + size_t(i) * out_px) * 3;
				for (int c = 0; c < 3; c++) out[di + c] = float(acc[c] / (wsum > 0 ? wsum : 1));
			}
		return out;
	};
	// rows: w -> nw (s.h rows), read straight from the bytes (no float copy of a 48 MP photo); then columns: h -> nh
	std::vector<float> h1 = axis(s.rgb, s.w, nw, s.h, size_t(s.w), 1, size_t(nw), 1, size_t(nw) * s.h);
	std::vector<float> v1 = axis(h1, s.h, nh, nw, 1, size_t(nw), 1, size_t(nw), size_t(nw) * nh);
	Img d;
	d.w = nw;
	d.h = nh;
	d.rgb.resize(v1.size());
	for (size_t i = 0; i < v1.size(); i++) d.rgb[i] = uint8_t(std::lround(std::clamp(v1[i], 0.f, 255.f)));
	return d;
}

// ---- JPEG (libjpeg): its errors longjmp back here, never exit()
struct JErr { jpeg_error_mgr pub; jmp_buf jb; char msg[JMSG_LENGTH_MAX]; };
void jerr_exit(j_common_ptr c)
{
	JErr *e = reinterpret_cast<JErr *>(c->err);
	(*c->err->format_message)(c, e->msg);
	longjmp(e->jb, 1);
}
void jerr_quiet(j_common_ptr) {}   // libjpeg's warnings ("Premature end of JPEG file") are not for the console

// Decode with libjpeg's own downscaling (1/2, 1/4, 1/8: far faster on a 12 MP photo) to no smaller than `want`
// on the longest side; the EXIF orientation is returned.
bool decode_jpeg(const std::string &in, int want, Img &out, int &orientation, std::string &err)
{
	jpeg_decompress_struct ci;
	JErr je;
	ci.err = jpeg_std_error(&je.pub);
	je.pub.error_exit = jerr_exit;
	je.pub.output_message = jerr_quiet;
	je.msg[0] = 0;
	if (setjmp(je.jb)) { jpeg_destroy_decompress(&ci); err = std::string("JPEG: ") + je.msg; return false; }
	jpeg_create_decompress(&ci);
	jpeg_mem_src(&ci, reinterpret_cast<const unsigned char *>(in.data()), (unsigned long)in.size());
	jpeg_save_markers(&ci, JPEG_APP0 + 1, 0xFFFF);
	jpeg_read_header(&ci, TRUE);
	orientation = 1;
	for (jpeg_saved_marker_ptr m = ci.marker_list; m; m = m->next)
		if (m->marker == JPEG_APP0 + 1) { const int o = exif_orientation(m->data, m->data_length); if (o != 1) { orientation = o; break; } }
	const int longest = int(std::max(ci.image_width, ci.image_height));
	int denom = 1;
	while (denom < 8 && longest / (denom * 2) >= want) denom *= 2;
	ci.scale_num = 1;
	ci.scale_denom = unsigned(denom);
	ci.out_color_space = JCS_RGB;
	jpeg_start_decompress(&ci);
	out.w = int(ci.output_width);
	out.h = int(ci.output_height);
	out.rgb.assign(size_t(out.w) * out.h * 3, 0);
	while (ci.output_scanline < ci.output_height) {
		JSAMPROW row = &out.rgb[size_t(ci.output_scanline) * out.w * 3];
		jpeg_read_scanlines(&ci, &row, 1);
	}
	jpeg_finish_decompress(&ci);
	jpeg_destroy_decompress(&ci);
	return true;
}

bool encode_jpeg(const Img &im, int quality, std::string &out, std::string &err)
{
	jpeg_compress_struct ci;
	JErr je;
	unsigned char *buf = nullptr;
	unsigned long len = 0;
	ci.err = jpeg_std_error(&je.pub);
	je.pub.error_exit = jerr_exit;
	je.pub.output_message = jerr_quiet;
	je.msg[0] = 0;
	if (setjmp(je.jb)) { jpeg_destroy_compress(&ci); std::free(buf); err = std::string("JPEG: ") + je.msg; return false; }
	jpeg_create_compress(&ci);
	jpeg_mem_dest(&ci, &buf, &len);
	ci.image_width = JDIMENSION(im.w);
	ci.image_height = JDIMENSION(im.h);
	ci.input_components = 3;
	ci.in_color_space = JCS_RGB;
	jpeg_set_defaults(&ci);
	jpeg_set_quality(&ci, quality, TRUE);
	ci.optimize_coding = TRUE;
	ci.write_JFIF_header = TRUE;      // the plain JFIF header only: no EXIF, no comment, nothing of the original
	jpeg_start_compress(&ci, TRUE);
	while (ci.next_scanline < ci.image_height) {
		JSAMPROW row = const_cast<JSAMPROW>(&im.rgb[size_t(ci.next_scanline) * im.w * 3]);
		jpeg_write_scanlines(&ci, &row, 1);
	}
	jpeg_finish_compress(&ci);
	jpeg_destroy_compress(&ci);
	out.assign(reinterpret_cast<char *>(buf), len);
	std::free(buf);
	return true;
}

// a transparent pixel over white (a PNG or WebP with alpha)
void flatten(const uint8_t *rgba, int w, int h, Img &out)
{
	out.w = w;
	out.h = h;
	out.rgb.resize(size_t(w) * h * 3);
	for (size_t i = 0; i < size_t(w) * h; i++) {
		const unsigned a = rgba[i * 4 + 3];
		for (int c = 0; c < 3; c++) out.rgb[i * 3 + c] = uint8_t((rgba[i * 4 + c] * a + 255 * (255 - a) + 127) / 255);
	}
}

#ifdef SIGNUM_IMG_PNG
bool decode_png(const std::string &in, Img &out, std::string &err)
{
	png_image pi;
	std::memset(&pi, 0, sizeof pi);
	pi.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&pi, in.data(), in.size())) { err = std::string("PNG: ") + pi.message; return false; }
	pi.format = PNG_FORMAT_RGBA;
	if (uint64_t(pi.width) * pi.height > 100000000ull) { png_image_free(&pi); err = "PNG: larger than 100 megapixels"; return false; }
	std::vector<uint8_t> buf(PNG_IMAGE_SIZE(pi));
	if (!png_image_finish_read(&pi, nullptr, buf.data(), 0, nullptr)) { err = std::string("PNG: ") + pi.message; png_image_free(&pi); return false; }
	flatten(buf.data(), int(pi.width), int(pi.height), out);
	png_image_free(&pi);
	return true;
}
#endif

#ifdef SIGNUM_IMG_WEBP
bool decode_webp(const std::string &in, Img &out, std::string &err)
{
	int w = 0, h = 0;
	uint8_t *p = WebPDecodeRGBA(reinterpret_cast<const uint8_t *>(in.data()), in.size(), &w, &h);
	if (!p) { err = "WebP: cannot decode"; return false; }
	flatten(p, w, h, out);
	WebPFree(p);
	return true;
}
bool encode_webp(const Img &im, int quality, std::string &out, std::string &err)
{
	uint8_t *p = nullptr;
	const size_t n = WebPEncodeRGB(im.rgb.data(), im.w, im.h, im.w * 3, float(quality), &p);   // the bare image: no EXIF/XMP/ICC chunks
	if (!n || !p) { err = "WebP: cannot encode"; return false; }
	out.assign(reinterpret_cast<char *>(p), n);
	WebPFree(p);
	return true;
}
#endif

#ifdef SIGNUM_IMG_HEIF
bool decode_heif(const std::string &in, Img &out, std::string &err)
{
	heif_context *ctx = heif_context_alloc();
	heif_image_handle *hd = nullptr;
	heif_image *img = nullptr;
	bool ok = false;
	heif_error e = heif_context_read_from_memory_without_copy(ctx, in.data(), in.size(), nullptr);
	if (e.code == heif_error_Ok) e = heif_context_get_primary_image_handle(ctx, &hd);
	if (e.code == heif_error_Ok) e = heif_decode_image(hd, &img, heif_colorspace_RGB, heif_chroma_interleaved_RGB, nullptr);   // turned upright (irot/imir) by libheif
	if (e.code == heif_error_Ok) {
		int stride = 0;
		const uint8_t *p = heif_image_get_plane_readonly(img, heif_channel_interleaved, &stride);
		const int w = heif_image_get_width(img, heif_channel_interleaved), h = heif_image_get_height(img, heif_channel_interleaved);
		if (p && w > 0 && h > 0) {
			out.w = w;
			out.h = h;
			out.rgb.resize(size_t(w) * h * 3);
			for (int y = 0; y < h; y++) std::memcpy(&out.rgb[size_t(y) * w * 3], p + size_t(y) * stride, size_t(w) * 3);
			ok = true;
		} else err = "HEIC: no image data";
	} else err = std::string("HEIC: ") + (e.message ? e.message : "cannot decode") + " (a HEVC decoder may be missing: libheif-plugin-libde265)";
	if (img) heif_image_release(img);
	if (hd) heif_image_handle_release(hd);
	heif_context_free(ctx);
	return ok;
}
#endif

std::string kind_of(const std::string &b)
{
	const auto *u = reinterpret_cast<const unsigned char *>(b.data());
	if (b.size() >= 3 && u[0] == 0xFF && u[1] == 0xD8 && u[2] == 0xFF) return "jpeg";
	if (b.size() >= 8 && std::memcmp(u, "\x89PNG\r\n\x1a\n", 8) == 0) return "png";
	if (b.size() >= 12 && std::memcmp(u, "RIFF", 4) == 0 && std::memcmp(u + 8, "WEBP", 4) == 0) return "webp";
	if (b.size() >= 12 && std::memcmp(u + 4, "ftyp", 4) == 0) {
		const std::string brand(b.data() + 8, 4);
		if (brand == "heic" || brand == "heix" || brand == "hevc" || brand == "heim" || brand == "heis" || brand == "mif1" || brand == "msf1" || brand == "avif") return "heic";
	}
	return "";
}

}  // namespace

std::string radio_copy_inputs()
{
	std::string s = "jpeg";
#ifdef SIGNUM_IMG_PNG
	s += ",png";
#endif
#ifdef SIGNUM_IMG_WEBP
	s += ",webp";
#endif
#ifdef SIGNUM_IMG_HEIF
	s += ",heic";
#endif
	return s;
}
std::string radio_copy_outputs()
{
#ifdef SIGNUM_IMG_WEBP
	return "jpeg,webp";
#else
	return "jpeg";
#endif
}

bool radio_copy_can(const std::string &path)
{
	const std::string e = ext_of(path);
	if (e == "jpg" || e == "jpeg") return true;
#ifdef SIGNUM_IMG_PNG
	if (e == "png") return true;
#endif
#ifdef SIGNUM_IMG_WEBP
	if (e == "webp") return true;
#endif
#ifdef SIGNUM_IMG_HEIF
	if (e == "heic" || e == "heif") return true;
#endif
	return false;
}

RadioCopy make_radio_copy(const std::string &bytes, int longest, const std::string &fmt, int quality)
{
	RadioCopy r;
	longest = std::clamp(longest, 64, 4096);
	quality = std::clamp(quality, 10, 95);
	r.fmt = fmt == "webp" ? "webp" : "jpeg";
	Img im;
	int orient_ = 1;
	const std::string k = kind_of(bytes);
	bool ok = false;
	if (k == "jpeg") ok = decode_jpeg(bytes, longest, im, orient_, r.err);
#ifdef SIGNUM_IMG_PNG
	else if (k == "png") ok = decode_png(bytes, im, r.err);
#endif
#ifdef SIGNUM_IMG_WEBP
	else if (k == "webp") ok = decode_webp(bytes, im, r.err);
#endif
#ifdef SIGNUM_IMG_HEIF
	else if (k == "heic") ok = decode_heif(bytes, im, r.err);
#endif
	else r.err = k.empty() ? "not an image this build can read (" + radio_copy_inputs() + ")" : k + " images are not supported by this build (" + radio_copy_inputs() + ")";
	if (!ok) return r;
	im = orient(im, orient_);
	// the size of the upright original (libjpeg may have decoded it scaled already)
	r.src_w = im.w;
	r.src_h = im.h;
	const int lw = std::max(im.w, im.h);
	if (lw > longest) {
		const double s = double(longest) / lw;
		im = shrink(im, std::max(1, int(std::lround(im.w * s))), std::max(1, int(std::lround(im.h * s))));
	}
	r.w = im.w;
	r.h = im.h;
#ifdef SIGNUM_IMG_WEBP
	if (r.fmt == "webp") { r.ok = encode_webp(im, quality, r.data, r.err); return r; }
#else
	if (r.fmt == "webp") { r.err = "this build writes JPEG only (no libwebp)"; return r; }
#endif
	r.ok = encode_jpeg(im, quality, r.data, r.err);
	return r;
}

#endif  // SIGNUM_IMAGES

}  // namespace hfsync
