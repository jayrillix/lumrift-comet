#pragma once
// Small QR code encoder (byte mode, error correction level M, versions 1-6:
// up to 106 bytes), written for the drop zone's "scan to connect" code.
#include <string>
#include <vector>

struct QrCode {
    int size = 0;                 // modules per side
    std::vector<bool> modules;    // row-major, true = dark
    bool at(int x, int y) const { return modules[y * size + x]; }
};

// Returns false if the text is too long.
bool qrEncode(const std::string& text, QrCode& out);
