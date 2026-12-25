#pragma once

#include <map>
#include <string>

namespace tto {

// A text that does not parse as a whole is taken line by line, so that a typing mistake in one place does not hide what another says.
std::map<std::string, std::string> loose_values(const std::string& text);

}
