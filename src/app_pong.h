// Circle Pong window on Windows (View ▸ Games and stats ▸ Circle Pong...).
// Allocates its state, timer, and offscreen buffer only while open; closing frees everything.
#pragma once

namespace app {

void ShowCirclePong();
bool CirclePongOpen();
void CloseCirclePong();
void CirclePongTheme();
void CirclePongSyncSettings();

}  // namespace app
