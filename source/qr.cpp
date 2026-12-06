#include "qr.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace {

const int MAX_VERSION = 6;
// Error correction level M, indexed by version (1-based).
const int ECC_PER_BLOCK[MAX_VERSION + 1] = {0, 10, 16, 26, 18, 24, 16};
const int NUM_BLOCKS[MAX_VERSION + 1] = {0, 1, 1, 1, 2, 2, 4};
const int FORMAT_BITS_M = 0;

int rawDataModules(int ver) {
    int r = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int n = ver / 7 + 2;
        r -= (25 * n - 10) * n - 55;
    }
    return r;
}
int dataCodewords(int ver) { return rawDataModules(ver) / 8 - ECC_PER_BLOCK[ver] * NUM_BLOCKS[ver]; }

uint8_t gfMul(uint8_t x, uint8_t y) {
    int z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return (uint8_t)z;
}

std::vector<uint8_t> rsDivisor(int degree) {
    std::vector<uint8_t> r(degree);
    r.back() = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; i++) {
        for (size_t j = 0; j < r.size(); j++) {
            r[j] = gfMul(r[j], root);
            if (j + 1 < r.size()) r[j] ^= r[j + 1];
        }
        root = gfMul(root, 0x02);
    }
    return r;
}

std::vector<uint8_t> rsRemainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& div) {
    std::vector<uint8_t> r(div.size());
    for (uint8_t b : data) {
        uint8_t f = b ^ r[0];
        r.erase(r.begin());
        r.push_back(0);
        for (size_t i = 0; i < r.size(); i++) r[i] ^= gfMul(div[i], f);
    }
    return r;
}

struct Grid {
    int size;
    std::vector<bool> dark, func;
    explicit Grid(int s) : size(s), dark(s * s), func(s * s) {}
    void setFunc(int x, int y, bool d) {
        dark[y * size + x] = d;
        func[y * size + x] = true;
    }
    bool get(int x, int y) const { return dark[y * size + x]; }
};

void drawFinder(Grid& g, int cx, int cy) {
    for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
            int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= g.size || y >= g.size) continue;
            int d = std::max(std::abs(dx), std::abs(dy));
            g.setFunc(x, y, d != 2 && d != 4);
        }
}

void drawAlignment(Grid& g, int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++)
        for (int dx = -2; dx <= 2; dx++) g.setFunc(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
}

std::vector<int> alignmentPositions(int ver, int size) {
    if (ver == 1) return {};
    int n = ver / 7 + 2;
    int step = (ver * 4 + n * 2 + 1) / (n * 2 - 2) * 2;
    std::vector<int> r;
    for (int i = 0, pos = size - 7; i < n - 1; i++, pos -= step) r.insert(r.begin(), pos);
    r.insert(r.begin(), 6);
    return r;
}

void drawFormat(Grid& g, int mask) {
    int data = FORMAT_BITS_M << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
    auto bit = [bits](int i) { return ((bits >> i) & 1) != 0; };
    int s = g.size;
    for (int i = 0; i <= 5; i++) g.setFunc(8, i, bit(i));
    g.setFunc(8, 7, bit(6));
    g.setFunc(8, 8, bit(7));
    g.setFunc(7, 8, bit(8));
    for (int i = 9; i < 15; i++) g.setFunc(14 - i, 8, bit(i));
    for (int i = 0; i < 8; i++) g.setFunc(s - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; i++) g.setFunc(8, s - 15 + i, bit(i));
    g.setFunc(8, s - 8, true);  // always-dark module
}

void drawFunctionPatterns(Grid& g, int ver) {
    int s = g.size;
    for (int i = 0; i < s; i++) {
        g.setFunc(6, i, i % 2 == 0);
        g.setFunc(i, 6, i % 2 == 0);
    }
    drawFinder(g, 3, 3);
    drawFinder(g, s - 4, 3);
    drawFinder(g, 3, s - 4);
    std::vector<int> al = alignmentPositions(ver, s);
    int n = (int)al.size();
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
            drawAlignment(g, al[i], al[j]);
        }
    drawFormat(g, 0);  // placeholder, replaced once the mask is chosen
}

void drawCodewords(Grid& g, const std::vector<uint8_t>& data) {
    size_t i = 0;
    int s = g.size;
    for (int right = s - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < s; vert++)
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool upward = ((right + 1) & 2) == 0;
                int y = upward ? s - 1 - vert : vert;
                if (!g.func[y * s + x] && i < data.size() * 8) {
                    g.dark[y * s + x] = ((data[i >> 3] >> (7 - (i & 7))) & 1) != 0;
                    i++;
                }
            }
    }
}

void applyMask(Grid& g, int m) {
    for (int y = 0; y < g.size; y++)
        for (int x = 0; x < g.size; x++) {
            bool inv;
            switch (m) {
                case 0: inv = (x + y) % 2 == 0; break;
                case 1: inv = y % 2 == 0; break;
                case 2: inv = x % 3 == 0; break;
                case 3: inv = (x + y) % 3 == 0; break;
                case 4: inv = (x / 3 + y / 2) % 2 == 0; break;
                case 5: inv = x * y % 2 + x * y % 3 == 0; break;
                case 6: inv = (x * y % 2 + x * y % 3) % 2 == 0; break;
                default: inv = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
            }
            int k = y * g.size + x;
            if (inv && !g.func[k]) g.dark[k] = !g.dark[k];
        }
}

// Standard penalty score; lower is easier for scanners to read.
long penalty(const Grid& g) {
    int s = g.size;
    long p = 0;
    for (int pass = 0; pass < 2; pass++)  // rows, then columns
        for (int a = 0; a < s; a++) {
            int run = 1;
            for (int b = 1; b <= s; b++) {
                bool same = b < s && (pass ? g.get(a, b) == g.get(a, b - 1) : g.get(b, a) == g.get(b - 1, a));
                if (same) run++;
                else {
                    if (run >= 5) p += run - 2;
                    run = 1;
                }
            }
            // finder-like 1:1:3:1:1 with light space on one side
            for (int b = 0; b + 10 < s; b++) {
                static const bool pat1[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
                static const bool pat2[11] = {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1};
                bool m1 = true, m2 = true;
                for (int k = 0; k < 11; k++) {
                    bool v = pass ? g.get(a, b + k) : g.get(b + k, a);
                    m1 = m1 && v == pat1[k];
                    m2 = m2 && v == pat2[k];
                }
                if (m1) p += 40;
                if (m2) p += 40;
            }
        }
    for (int y = 0; y + 1 < s; y++)
        for (int x = 0; x + 1 < s; x++) {
            bool c = g.get(x, y);
            if (c == g.get(x + 1, y) && c == g.get(x, y + 1) && c == g.get(x + 1, y + 1)) p += 3;
        }
    long darkCount = 0;
    for (bool d : g.dark) darkCount += d;
    long total = (long)s * s;
    long k = (std::labs(darkCount * 20 - total * 10) + total - 1) / total - 1;
    p += std::max(0L, k) * 10;
    return p;
}

}  // namespace

bool qrEncode(const std::string& text, QrCode& out) {
    int ver = 0;
    for (int v = 1; v <= MAX_VERSION; v++)
        if (dataCodewords(v) * 8 >= 4 + 8 + 8 * (int)text.size()) { ver = v; break; }
    if (!ver) return false;

    // Byte mode segment, terminator and padding.
    std::vector<bool> bits;
    auto put = [&bits](uint32_t val, int n) {
        for (int i = n - 1; i >= 0; i--) bits.push_back(((val >> i) & 1) != 0);
    };
    put(0x4, 4);
    put((uint32_t)text.size(), 8);
    for (unsigned char c : text) put(c, 8);
    int cap = dataCodewords(ver) * 8;
    put(0, std::min(4, cap - (int)bits.size()));
    put(0, (8 - (int)bits.size() % 8) % 8);
    for (uint8_t padByte = 0xEC; (int)bits.size() < cap; padByte ^= 0xEC ^ 0x11) put(padByte, 8);

    std::vector<uint8_t> data(bits.size() / 8);
    for (size_t i = 0; i < bits.size(); i++) data[i >> 3] |= (uint8_t)(bits[i] << (7 - (i & 7)));

    // Split into blocks, add error correction, interleave.
    int numBlocks = NUM_BLOCKS[ver], eccLen = ECC_PER_BLOCK[ver];
    int raw = rawDataModules(ver) / 8;
    int numShort = numBlocks - raw % numBlocks;
    int shortLen = raw / numBlocks;
    std::vector<uint8_t> div = rsDivisor(eccLen);
    std::vector<std::vector<uint8_t>> blocks;
    for (int i = 0, k = 0; i < numBlocks; i++) {
        int len = shortLen - eccLen + (i < numShort ? 0 : 1);
        std::vector<uint8_t> dat(data.begin() + k, data.begin() + k + len);
        k += len;
        std::vector<uint8_t> ecc = rsRemainder(dat, div);
        if (i < numShort) dat.push_back(0);
        dat.insert(dat.end(), ecc.begin(), ecc.end());
        blocks.push_back(dat);
    }
    std::vector<uint8_t> all;
    for (size_t i = 0; i < blocks[0].size(); i++)
        for (int j = 0; j < (int)blocks.size(); j++)
            if (i != (size_t)(shortLen - eccLen) || j >= numShort) all.push_back(blocks[j][i]);

    Grid g(ver * 4 + 17);
    drawFunctionPatterns(g, ver);
    drawCodewords(g, all);

    int best = 0;
    long bestScore = -1;
    for (int m = 0; m < 8; m++) {
        applyMask(g, m);
        drawFormat(g, m);
        long sc = penalty(g);
        if (bestScore < 0 || sc < bestScore) { bestScore = sc; best = m; }
        applyMask(g, m);  // undo
    }
    applyMask(g, best);
    drawFormat(g, best);

    out.size = g.size;
    out.modules = g.dark;
    return true;
}
