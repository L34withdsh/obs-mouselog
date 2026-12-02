#pragma once

#include "event.hpp"

namespace ml {

Settings LoadSettings();
void SaveSettings(const Settings &settings);
std::string SettingsPath();

} // namespace ml
