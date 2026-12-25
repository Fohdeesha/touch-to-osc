#pragma once

#include "control/commands.h"
#include "control/settings_store.h"

#include <string>
#include <vector>

namespace tto {

std::vector<std::string> describe_items(const SettingsStore& settings, const Commands& commands);

}
