// Linux Headphones page and its UI-thread integration points.
#pragma once
#include "draw.h"
#include "headsets.h"

namespace lx {
void StartHeadphones();
void StopHeadphones();
void HeadphonesTick();
// The HID headset's last battery reading and its name; -1 when it can't tell. Starts the headset
// poller and asks it for a fresh reading about once a minute.
int HeadsetBattery(std::wstring& name);
void SaveHeadphoneProfiles();
const EqSettings& HeadphonesGlobalEq();
float HeadphonesHeadroom();
void OpenHeadphones();  // panels.cpp selects its Headphones page
void PrepareHeadphonesPanel();
void DrawHeadphones(const Palette& p);
void HeadphonesMouseDown(float x, float y);
void HeadphonesWheel(float dy);
void HeadphonesKey(const SDL_KeyboardEvent& e);
int CheckLinuxHeadsets();
int CheckHeadphonesPanel();
}
