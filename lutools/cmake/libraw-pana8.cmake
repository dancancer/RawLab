# Backport upstream LibRaw multi-row Format-8 tiling (4d9bd21acd) and explicit
# 6-bit shift masking (ab3c06a944) while keeping the released 0.22.2 ABI intact.
# Because pana8_tags_t stays fixed at 5 entries inside LibRaw's ABI, multi-row
# or >5-tile tables (up to 5x5 grid, 12 tiles max) are re-read from the RW2 IFD
# only when the 5-entry single-row fast path cannot represent the layout.
replace_libraw(src/decoders/pana8.cpp [=[
	bool DecodeC8(
		pana8_bufio_t& bufio,
		unsigned int width, unsigned int height,
		LibRaw *libraw, uint16_t left_margin);
]=] [=[
	bool DecodeC8(
		pana8_bufio_t& bufio,
		unsigned int width, unsigned int height,
		LibRaw *libraw, uint16_t left_margin, uint16_t top_margin = 0);
]=])

replace_libraw(src/decoders/pana8.cpp [=[
void LibRaw::panasonicC8_load_raw()
{
	int errs = 0;
	unsigned totalw = 0;
	INT64 fsz = libraw_internal_data.internal_data.input->size();
	if (libraw_internal_data.unpacker_data.pana8.stripe_count > 5) errs++;
	for (int i = 0; i < libraw_internal_data.unpacker_data.pana8.stripe_count && i < 5; i++)
	{
		if (libraw_internal_data.unpacker_data.pana8.stripe_height[i] != imgdata.sizes.raw_height)
			errs++;
		if ( unsigned(libraw_internal_data.unpacker_data.pana8.stripe_left[i]) + unsigned(libraw_internal_data.unpacker_data.pana8.stripe_width[i]) > unsigned(imgdata.sizes.raw_width))
			errs++;
		if (libraw_internal_data.unpacker_data.pana8.stripe_offsets[i] < 0
			|| (libraw_internal_data.unpacker_data.pana8.stripe_offsets[i] + INT64((libraw_internal_data.unpacker_data.pana8.stripe_compressed_size[i] + 7u) / 8u)) > fsz)
			errs++;
		totalw += libraw_internal_data.unpacker_data.pana8.stripe_width[i];
	}
	if (totalw != imgdata.sizes.raw_width) errs++;
	if (errs)
		throw LIBRAW_EXCEPTION_IO_CORRUPT;

	pana8_param_t pana8_param(libraw_internal_data.unpacker_data.pana8);
	pana8_decode_loop(&pana8_param);
}
]=] [=[
namespace {
struct rawlab_pana8_tiles_t
{
	uint16_t cols;
	uint16_t rows;
	int count;
	INT64 offsets[12];
	uint16_t left[12];
	uint16_t top[12];
	uint32_t csize[12];
	uint16_t width[12];
	uint16_t height[12];
};

enum rawlab_pana8_status_t
{
	RAWLAB_PANA8_OK = 0,
	RAWLAB_PANA8_CORRUPT = 1,
	RAWLAB_PANA8_UNSUPPORTED = 2
};

struct rawlab_pana8_stream_guard_t
{
	LibRaw_abstract_datastream *input;
	INT64 saved_pos;
	explicit rawlab_pana8_stream_guard_t(LibRaw_abstract_datastream *s) : input(s), saved_pos(-1)
	{
		if (input)
		{
			input->lock();
			saved_pos = input->tell();
		}
	}
	~rawlab_pana8_stream_guard_t()
	{
		if (input)
		{
			if (saved_pos >= 0)
				input->seek(saved_pos, SEEK_SET);
			input->unlock();
		}
	}
};

inline uint16_t rawlab_pana8_u16(const uint8_t *p, bool le)
{
	return le ? uint16_t(p[0] | (uint16_t(p[1]) << 8))
	          : uint16_t((uint16_t(p[0]) << 8) | p[1]);
}

inline uint32_t rawlab_pana8_u32(const uint8_t *p, bool le)
{
	return le ? (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24))
	          : ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]));
}

rawlab_pana8_status_t rawlab_pana8_validate_tiles(const rawlab_pana8_tiles_t &tiles,
                                                  int raw_width, int raw_height, INT64 fsz)
{
	if (raw_width <= 0 || raw_height <= 0)
		return RAWLAB_PANA8_CORRUPT;
	if (tiles.cols == 0 || tiles.rows == 0)
		return RAWLAB_PANA8_CORRUPT;
	if (tiles.cols > 5 || tiles.rows > 5 || tiles.count < 1 || tiles.count > 12 ||
	    tiles.count != int(tiles.cols) * int(tiles.rows))
		return RAWLAB_PANA8_UNSUPPORTED;

	uint32_t row_w[5] = {0, 0, 0, 0, 0};
	uint32_t col_h[5] = {0, 0, 0, 0, 0};
	uint32_t row_h[5] = {0, 0, 0, 0, 0};
	uint32_t expected_top[5] = {0, 0, 0, 0, 0};
	for (int i = 0; i < tiles.count; i++)
	{
		int row = i / tiles.cols;
		int col = i % tiles.cols;
		if (tiles.width[i] < 2 || tiles.height[i] < 2)
			return RAWLAB_PANA8_CORRUPT;
		if ((tiles.width[i] & 1u) || (tiles.height[i] & 1u) ||
		    (tiles.left[i] & 1u) || (tiles.top[i] & 1u))
			return RAWLAB_PANA8_CORRUPT;
		if (col == 0)
		{
			row_h[row] = tiles.height[i];
			expected_top[row] = (row == 0) ? 0u : (expected_top[row - 1] + row_h[row - 1]);
		}
		else if (tiles.height[i] != row_h[row])
			return RAWLAB_PANA8_CORRUPT;
		if (uint32_t(tiles.top[i]) != expected_top[row] ||
		    uint32_t(tiles.left[i]) != row_w[row])
			return RAWLAB_PANA8_CORRUPT;
		if (uint32_t(tiles.top[i]) + uint32_t(tiles.height[i]) > uint32_t(raw_height) ||
		    uint32_t(tiles.left[i]) + uint32_t(tiles.width[i]) > uint32_t(raw_width))
			return RAWLAB_PANA8_CORRUPT;
		uint64_t exactbytes = (uint64_t(tiles.csize[i]) + 7u) / 8u;
		if (tiles.offsets[i] < 0 || exactbytes > 0xffffffffULL ||
		    tiles.offsets[i] > fsz || INT64(exactbytes) > fsz - tiles.offsets[i])
			return RAWLAB_PANA8_CORRUPT;
		row_w[row] += tiles.width[i];
		col_h[col] += tiles.height[i];
	}
	for (int row = 0; row < tiles.rows; row++)
		if (row_w[row] != uint32_t(raw_width))
			return RAWLAB_PANA8_CORRUPT;
	for (int col = 0; col < tiles.cols; col++)
		if (col_h[col] != uint32_t(raw_height))
			return RAWLAB_PANA8_CORRUPT;
	return RAWLAB_PANA8_OK;
}

rawlab_pana8_status_t rawlab_pana8_read_tiles(LibRaw_abstract_datastream *input, INT64 fsz,
                                              rawlab_pana8_tiles_t &out)
{
	out = rawlab_pana8_tiles_t{};
	if (!input || fsz < 8)
		return RAWLAB_PANA8_CORRUPT;

	rawlab_pana8_stream_guard_t guard(input);
	auto read_at = [&](INT64 off, void *dst, size_t len) -> bool {
		if (off < 0 || off > fsz || INT64(len) > fsz - off)
			return false;
		if (input->seek(off, SEEK_SET) != 0)
			return false;
		return input->read(dst, 1, len) == int(len);
	};

	uint8_t hdr[8];
	if (!read_at(0, hdr, sizeof(hdr)))
		return RAWLAB_PANA8_CORRUPT;
	bool le = false;
	if (hdr[0] == 'I' && hdr[1] == 'I')
		le = true;
	else if (hdr[0] == 'M' && hdr[1] == 'M')
		le = false;
	else
		return RAWLAB_PANA8_CORRUPT;
	uint16_t magic = rawlab_pana8_u16(hdr + 2, le);
	if (magic != 0x0055 && magic != 0x002A)
		return RAWLAB_PANA8_CORRUPT;

	INT64 ifd_off = INT64(rawlab_pana8_u32(hdr + 4, le));
	INT64 visited[8] = {0};
	for (int depth = 0; depth < 8 && ifd_off > 0; depth++)
	{
		for (int v = 0; v < depth; v++)
			if (visited[v] == ifd_off)
				return RAWLAB_PANA8_CORRUPT;
		visited[depth] = ifd_off;

		uint8_t cntbuf[2];
		if (!read_at(ifd_off, cntbuf, 2))
			return RAWLAB_PANA8_CORRUPT;
		uint16_t entries = rawlab_pana8_u16(cntbuf, le);
		if (entries > 512)
			return RAWLAB_PANA8_CORRUPT;

		unsigned found = 0;
		uint16_t raw_cols = 0, raw_rows = 0;
		uint8_t buf44[50], buf45[50], buf46[50], buf47[26], buf48[26];
		for (uint16_t i = 0; i < entries; i++)
		{
			uint8_t ent[12];
			if (!read_at(ifd_off + 2 + INT64(i) * 12, ent, 12))
				return RAWLAB_PANA8_CORRUPT;
			uint16_t tag = rawlab_pana8_u16(ent, le);
			uint16_t type = rawlab_pana8_u16(ent + 2, le);
			uint32_t len = rawlab_pana8_u32(ent + 4, le);
			if (tag == 0x0042 && type == 3 && len == 1)
			{
				raw_cols = rawlab_pana8_u16(ent + 8, le);
				found |= 1u << 0;
			}
			else if (tag == 0x0043 && type == 3 && len == 1)
			{
				raw_rows = rawlab_pana8_u16(ent + 8, le);
				found |= 1u << 1;
			}
			else if (tag >= 0x0044 && tag <= 0x0046 && type == 7 && len == 50)
			{
				uint8_t *dst = (tag == 0x0044) ? buf44 : ((tag == 0x0045) ? buf45 : buf46);
				if (!read_at(INT64(rawlab_pana8_u32(ent + 8, le)), dst, 50))
					return RAWLAB_PANA8_CORRUPT;
				found |= 1u << (tag - 0x0042);
			}
			else if ((tag == 0x0047 || tag == 0x0048) && type == 7 && len == 26)
			{
				uint8_t *dst = (tag == 0x0047) ? buf47 : buf48;
				if (!read_at(INT64(rawlab_pana8_u32(ent + 8, le)), dst, 26))
					return RAWLAB_PANA8_CORRUPT;
				found |= 1u << (tag - 0x0042);
			}
		}

		// Classify >5x5 or >12-tile grids even if future cameras widen tags 0x0044-0x0048.
		if ((found & 0x3u) == 0x3u && raw_cols > 0 && raw_rows > 0 &&
		    (raw_cols > 5 || raw_rows > 5 || uint64_t(raw_cols) * uint64_t(raw_rows) > 12))
			return RAWLAB_PANA8_UNSUPPORTED;

		if (found == 0x7fu)
		{
			if (raw_cols == 0 || raw_rows == 0)
				return RAWLAB_PANA8_CORRUPT;
			uint64_t total = uint64_t(raw_cols) * uint64_t(raw_rows);
			uint16_t n = uint16_t(total);
			if (rawlab_pana8_u16(buf44, le) != n || rawlab_pana8_u16(buf45, le) != n ||
			    rawlab_pana8_u16(buf46, le) != n || rawlab_pana8_u16(buf47, le) != n ||
			    rawlab_pana8_u16(buf48, le) != n)
				return RAWLAB_PANA8_CORRUPT;

			out.cols = raw_cols;
			out.rows = raw_rows;
			out.count = int(n);
			for (int i = 0; i < out.count; i++)
			{
				out.offsets[i] = INT64(rawlab_pana8_u32(buf44 + 2 + 4 * i, le));
				uint32_t raw_pos = rawlab_pana8_u32(buf45 + 2 + 4 * i, le);
				out.left[i] = uint16_t(raw_pos & 0xffffu);
				uint16_t packed_top = uint16_t(raw_pos >> 16);
				out.csize[i] = rawlab_pana8_u32(buf46 + 2 + 4 * i, le);
				out.width[i] = rawlab_pana8_u16(buf47 + 2 + 2 * i, le);
				out.height[i] = rawlab_pana8_u16(buf48 + 2 + 2 * i, le);
				uint32_t computed_top = 0;
				for (int xtile = i - out.cols; xtile >= 0; xtile -= out.cols)
					computed_top += out.height[xtile];
				if (computed_top > 0xffffu || (packed_top != 0 && packed_top != computed_top))
					return RAWLAB_PANA8_CORRUPT;
				out.top[i] = uint16_t(computed_top);
			}
			return RAWLAB_PANA8_OK;
		}

		uint8_t nextbuf[4];
		if (!read_at(ifd_off + 2 + INT64(entries) * 12, nextbuf, 4))
			return RAWLAB_PANA8_CORRUPT;
		ifd_off = INT64(rawlab_pana8_u32(nextbuf, le));
	}
	return RAWLAB_PANA8_CORRUPT;
}
} // namespace

void LibRaw::panasonicC8_load_raw()
{
	INT64 fsz = libraw_internal_data.internal_data.input->size();
	const pana8_tags_t &meta = libraw_internal_data.unpacker_data.pana8;
	rawlab_pana8_tiles_t tiles{};
	bool fast_path = (meta.stripe_count >= 1 && meta.stripe_count <= 5 && meta.tag43 <= 1);
	if (fast_path)
	{
		tiles.cols = meta.stripe_count;
		tiles.rows = 1;
		tiles.count = meta.stripe_count;
		for (int i = 0; i < tiles.count; i++)
		{
			tiles.offsets[i] = meta.stripe_offsets[i];
			tiles.left[i] = meta.stripe_left[i];
			tiles.top[i] = 0;
			tiles.csize[i] = meta.stripe_compressed_size[i];
			tiles.width[i] = meta.stripe_width[i];
			tiles.height[i] = meta.stripe_height[i];
		}
		if (rawlab_pana8_validate_tiles(tiles, imgdata.sizes.raw_width, imgdata.sizes.raw_height, fsz) != RAWLAB_PANA8_OK)
			fast_path = false;
	}
	if (!fast_path)
	{
		rawlab_pana8_status_t st = rawlab_pana8_read_tiles(libraw_internal_data.internal_data.input, fsz, tiles);
		if (st == RAWLAB_PANA8_OK)
			st = rawlab_pana8_validate_tiles(tiles, imgdata.sizes.raw_width, imgdata.sizes.raw_height, fsz);
		if (st == RAWLAB_PANA8_UNSUPPORTED)
			throw LIBRAW_EXCEPTION_UNSUPPORTED_FORMAT;
		if (st != RAWLAB_PANA8_OK)
			throw LIBRAW_EXCEPTION_IO_CORRUPT;
	}

	pana8_param_t pana8_param(meta);
	if (fast_path)
	{
		pana8_decode_loop(&pana8_param);
		return;
	}

	int errs = 0;
#ifdef LIBRAW_USE_OPENMP
#pragma omp parallel for
#endif
	for (int stream = 0; stream < tiles.count; stream++)
	{
		unsigned exactbytes = unsigned((uint64_t(tiles.csize[stream]) + 7u) / 8u);
		pana8_bufio_t bufio(libraw_internal_data.internal_data.input, tiles.offsets[stream], exactbytes);
		if (!pana8_param.DecodeC8(bufio, tiles.width[stream], tiles.height[stream],
		                          this, tiles.left[stream], tiles.top[stream]))
		{
#ifdef LIBRAW_USE_OPENMP
#pragma omp atomic
#endif
			errs++;
		}
	}
	if (errs)
		throw LIBRAW_EXCEPTION_IO_CORRUPT;
}
]=])

replace_libraw(src/decoders/pana8.cpp [=[
bool pana8_param_t::DecodeC8(pana8_bufio_t &bufio, unsigned int width, unsigned int height, LibRaw *libraw,
                             uint16_t left_margin)
]=] [=[
bool pana8_param_t::DecodeC8(pana8_bufio_t &bufio, unsigned int width, unsigned int height, LibRaw *libraw,
                             uint16_t left_margin, uint16_t top_margin)
]=])

replace_libraw(src/decoders/pana8.cpp
    "int32_t v39 = (uint16_t)((uint64_t)v38 >> ((uint8_t)v37 - (uint8_t)huff_index)) << ((huff_coeff[huff_index] >> 24) & 0xffu);"
    "int32_t v39 = (uint16_t)((uint64_t)v38 >> (((uint8_t)v37 - (uint8_t)huff_index)&63)) << ((huff_coeff[huff_index] >> 24) & 63);")

replace_libraw(src/decoders/pana8.cpp [=[
		  int destrow = current_row * 2;
		  uint16_t *destrow0 = libraw->imgdata.rawdata.raw_image + (destrow * libraw->imgdata.sizes.raw_width) + left_margin;
		  uint16_t *destrow1 =
			  libraw->imgdata.rawdata.raw_image + (destrow + 1) * libraw->imgdata.sizes.raw_width + left_margin;
]=] [=[
		  size_t destrow = size_t(top_margin) + size_t(current_row) * 2u;
		  size_t raw_w = size_t(libraw->imgdata.sizes.raw_width);
		  uint16_t *destrow0 = libraw->imgdata.rawdata.raw_image + destrow * raw_w + left_margin;
		  uint16_t *destrow1 = libraw->imgdata.rawdata.raw_image + (destrow + 1u) * raw_w + left_margin;
]=])
