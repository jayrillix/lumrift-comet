#pragma once
// Phone as a controller: Comet serves a small controller page on the local network; a phone that
// scans the QR code (same Wi-Fi) becomes the next player. Buttons travel over a WebSocket.
#include <cstdint>
#include <string>

namespace phonepad {
bool start(std::string& url, std::string& err);  // starts the server (once); url for the QR code
void stop();
bool running();
int phones();                 // connected phones
uint64_t held(int player);    // Switch-layout buttons (HidNpadButton_*) a phone holds for player 0-3
}  // namespace phonepad
