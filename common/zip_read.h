// zip_read.h -- read files out of a .zip / .sb3, no external libraries.
//
// An .sb3 is a zip: project.json plus the costume and sound files. Scratch writes
// it with DEFLATE compression, so reading one needs two things:
//   1. the zip container format: find each file via the "central directory"
//   2. an inflate (DEFLATE decoder) for the compressed data
//
// The inflate below follows the structure of Mark Adler's public-domain "puff.c",
// which is written to be readable rather than fast. Fine for project-sized files.
//
// Usage:
//   ziprd::Zip zip(bytesOfTheFile);
//   if (zip.has("project.json")) std::string json = zip.read("project.json");
#pragma once

#include "ir.h"   // for fail()

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ziprd {

// ============================================================================
// 1. Inflate (RFC 1951)
// ============================================================================

namespace detail {

constexpr int MAXBITS = 15;     // longest Huffman code
constexpr int MAXLCODES = 286;  // literal/length symbols in a dynamic block
constexpr int MAXDCODES = 30;   // distance symbols
constexpr int FIXLCODES = 288;  // literal/length symbols in a fixed block

// A canonical Huffman code, stored as "how many codes of each length" plus the
// symbols sorted by code. Decoding walks it one bit at a time.
struct Huffman {
    short count[MAXBITS + 1];
    short symbol[FIXLCODES];
};

struct State {
    const unsigned char* in;
    size_t inlen;
    size_t incnt = 0;
    int bitbuf = 0;
    int bitcnt = 0;
    std::string* out;
};

// Take `need` bits from the input, least significant first
inline int bits(State& s, int need) {
    long val = s.bitbuf;
    while (s.bitcnt < need) {
        if (s.incnt == s.inlen) fail("zip: compressed data ended unexpectedly");
        val |= (long)s.in[s.incnt++] << s.bitcnt;
        s.bitcnt += 8;
    }
    s.bitbuf = (int)(val >> need);
    s.bitcnt -= need;
    return (int)(val & ((1L << need) - 1));
}

// Build a Huffman table from the code length of each symbol.
// Returns 0 if the code is complete, >0 if incomplete, <0 if over-subscribed.
inline int construct(Huffman& h, const short* length, int n) {
    for (int len = 0; len <= MAXBITS; len++) h.count[len] = 0;
    for (int sym = 0; sym < n; sym++) h.count[length[sym]]++;
    if (h.count[0] == n) return 0;  // no codes at all

    int left = 1;
    for (int len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }

    short offs[MAXBITS + 1];
    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++) offs[len + 1] = offs[len] + h.count[len];
    for (int sym = 0; sym < n; sym++)
        if (length[sym] != 0) h.symbol[offs[length[sym]]++] = (short)sym;
    return left;
}

// Read one symbol using table `h`
inline int decode(State& s, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAXBITS; len++) {
        code |= bits(s, 1);
        int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    fail("zip: invalid compressed data (bad Huffman code)");
}

// Decode literal/length + distance pairs until the end-of-block symbol
inline void codes(State& s, const Huffman& lencode, const Huffman& distcode) {
    static const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                   35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                   3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                    8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                   7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    int symbol;
    do {
        symbol = decode(s, lencode);
        if (symbol < 256) {
            s.out->push_back((char)symbol);             // a plain byte
        } else if (symbol > 256) {                      // copy `len` bytes from `dist` back
            symbol -= 257;
            if (symbol >= 29) fail("zip: invalid compressed data (bad length code)");
            int len = lens[symbol] + bits(s, lext[symbol]);
            symbol = decode(s, distcode);
            if (symbol >= 30) fail("zip: invalid compressed data (bad distance code)");
            size_t dist = (size_t)dists[symbol] + bits(s, dext[symbol]);
            if (dist > s.out->size()) fail("zip: invalid compressed data (distance too far back)");
            while (len--) s.out->push_back((*s.out)[s.out->size() - dist]);  // may overlap itself
            symbol = 0;
        }
    } while (symbol != 256);
}

inline void stored(State& s) {
    s.bitbuf = 0;  // stored blocks start on a byte boundary
    s.bitcnt = 0;
    if (s.incnt + 4 > s.inlen) fail("zip: compressed data ended unexpectedly");
    unsigned len = s.in[s.incnt] | (s.in[s.incnt + 1] << 8);
    unsigned nlen = s.in[s.incnt + 2] | (s.in[s.incnt + 3] << 8);
    s.incnt += 4;
    if (len != (~nlen & 0xffff)) fail("zip: invalid stored block length");
    if (s.incnt + len > s.inlen) fail("zip: compressed data ended unexpectedly");
    s.out->append((const char*)s.in + s.incnt, len);
    s.incnt += len;
}

inline void fixedBlock(State& s) {
    static Huffman lencode, distcode;
    static bool ready = false;
    if (!ready) {
        short lengths[FIXLCODES];
        int sym = 0;
        for (; sym < 144; sym++) lengths[sym] = 8;
        for (; sym < 256; sym++) lengths[sym] = 9;
        for (; sym < 280; sym++) lengths[sym] = 7;
        for (; sym < FIXLCODES; sym++) lengths[sym] = 8;
        construct(lencode, lengths, FIXLCODES);
        for (sym = 0; sym < MAXDCODES; sym++) lengths[sym] = 5;
        construct(distcode, lengths, MAXDCODES);
        ready = true;
    }
    codes(s, lencode, distcode);
}

inline void dynamicBlock(State& s) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[MAXLCODES + MAXDCODES];
    Huffman lencode, distcode;

    int nlen = bits(s, 5) + 257;
    int ndist = bits(s, 5) + 1;
    int ncode = bits(s, 4) + 4;
    if (nlen > MAXLCODES || ndist > MAXDCODES) fail("zip: invalid dynamic block header");

    // the code lengths are themselves Huffman coded
    int index = 0;
    for (; index < ncode; index++) lengths[order[index]] = (short)bits(s, 3);
    for (; index < 19; index++) lengths[order[index]] = 0;
    if (construct(lencode, lengths, 19) != 0) fail("zip: invalid dynamic block code lengths");

    index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(s, lencode);
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
        } else {
            int len = 0;
            if (symbol == 16) {
                if (index == 0) fail("zip: invalid dynamic block (repeat with nothing before it)");
                len = lengths[index - 1];
                symbol = 3 + bits(s, 2);
            } else if (symbol == 17) {
                symbol = 3 + bits(s, 3);
            } else {
                symbol = 11 + bits(s, 7);
            }
            if (index + symbol > nlen + ndist) fail("zip: invalid dynamic block (too many lengths)");
            while (symbol--) lengths[index++] = (short)len;
        }
    }
    if (lengths[256] == 0) fail("zip: invalid dynamic block (no end-of-block code)");

    int err = construct(lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) fail("zip: invalid literal/length code");
    err = construct(distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) fail("zip: invalid distance code");

    codes(s, lencode, distcode);
}

}  // namespace detail

inline std::string inflate(const unsigned char* data, size_t len, size_t expectedSize) {
    std::string out;
    out.reserve(expectedSize);
    detail::State s;
    s.in = data;
    s.inlen = len;
    s.out = &out;

    int last;
    do {
        last = detail::bits(s, 1);
        int type = detail::bits(s, 2);
        if (type == 0)      detail::stored(s);
        else if (type == 1) detail::fixedBlock(s);
        else if (type == 2) detail::dynamicBlock(s);
        else                fail("zip: invalid compressed block type");
    } while (!last);
    return out;
}

// ============================================================================
// 2. The zip container
// ============================================================================

// CRC-32, the checksum zips store for every file (also used by the zip writer in ir2s)
inline uint32_t crc32(const std::string& data) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char ch : data) c = table[(c ^ ch) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// True if the bytes start like a zip file ("PK\3\4")
inline bool looksLikeZip(const std::string& bytes) {
    return bytes.size() >= 4 && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4;
}

class Zip {
public:
    explicit Zip(std::string bytes) : data_(std::move(bytes)) { parse(); }

    bool has(const std::string& name) const { return entries_.count(name) > 0; }

    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (auto& [name, e] : entries_) out.push_back(name);
        return out;
    }

    std::string read(const std::string& name) const {
        auto it = entries_.find(name);
        if (it == entries_.end()) fail("zip: no file named '" + name + "' inside");
        const Entry& e = it->second;

        // The local header repeats the name, then the data follows. Its own size fields
        // can be zero (when a "data descriptor" is used), so only the central directory's
        // sizes are trusted.
        if (u32(e.localOffset) != 0x04034b50) fail("zip: corrupt file (bad local header)");
        size_t start = e.localOffset + 30 + u16(e.localOffset + 26) + u16(e.localOffset + 28);
        if (start + e.compSize > data_.size()) fail("zip: file is truncated");

        const unsigned char* p = (const unsigned char*)data_.data() + start;
        std::string out;
        if (e.method == 0)      out.assign((const char*)p, e.compSize);
        else if (e.method == 8) out = inflate(p, e.compSize, e.size);
        else fail("zip: '" + name + "' uses an unsupported compression method (" + std::to_string(e.method) + ")");

        if (out.size() != e.size) fail("zip: '" + name + "' came out the wrong size (corrupt?)");
        if (crc32(out) != e.crc) fail("zip: '" + name + "' failed its checksum (the file is corrupt)");
        return out;
    }

private:
    struct Entry {
        uint16_t method;
        uint32_t crc, compSize, size, localOffset;
    };
    std::string data_;
    std::unordered_map<std::string, Entry> entries_;

    // little-endian reads that refuse to go past the end of the file
    uint16_t u16(size_t o) const {
        if (o + 2 > data_.size()) fail("zip: file is truncated or corrupt");
        return (uint16_t)((unsigned char)data_[o] | ((unsigned char)data_[o + 1] << 8));
    }
    uint32_t u32(size_t o) const { return (uint32_t)u16(o) | ((uint32_t)u16(o + 2) << 16); }

    void parse() {
        // The "end of central directory" record is at the very end (a comment may follow it)
        if (data_.size() < 22) fail("zip: file is too small to be a zip");
        size_t eocd = std::string::npos;
        size_t lowest = data_.size() > 22 + 65535 ? data_.size() - 22 - 65535 : 0;
        for (size_t p = data_.size() - 22 + 1; p-- > lowest;)
            if (u32(p) == 0x06054b50) { eocd = p; break; }
        if (eocd == std::string::npos) fail("zip: this doesn't look like a zip file");

        uint32_t count = u16(eocd + 10);
        uint32_t cdOffset = u32(eocd + 16);
        if (count == 0xFFFF || cdOffset == 0xFFFFFFFFu) fail("zip: zip64 files are not supported");

        size_t pos = cdOffset;
        for (uint32_t i = 0; i < count; i++) {
            if (u32(pos) != 0x02014b50) fail("zip: corrupt central directory");
            Entry e;
            e.method = u16(pos + 10);
            e.crc = u32(pos + 16);
            e.compSize = u32(pos + 20);
            e.size = u32(pos + 24);
            uint16_t nameLen = u16(pos + 28), extraLen = u16(pos + 30), commentLen = u16(pos + 32);
            e.localOffset = u32(pos + 42);
            if (pos + 46 + nameLen > data_.size()) fail("zip: corrupt central directory");
            entries_[data_.substr(pos + 46, nameLen)] = e;
            pos += 46 + nameLen + extraLen + commentLen;
        }
    }
};

}  // namespace ziprd
