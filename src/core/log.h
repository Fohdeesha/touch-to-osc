#pragma once

namespace tto::log {

enum class Level : int { crit = 2, err = 3, warning = 4, notice = 5, info = 6, debug = 7 };

void set_min_level(Level level);
Level min_level();
bool parse_level(const char* name, Level& out);

void write(Level level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

}

#define TTO_CRIT(...) ::tto::log::write(::tto::log::Level::crit, __VA_ARGS__)
#define TTO_ERR(...) ::tto::log::write(::tto::log::Level::err, __VA_ARGS__)
#define TTO_WARN(...) ::tto::log::write(::tto::log::Level::warning, __VA_ARGS__)
#define TTO_NOTICE(...) ::tto::log::write(::tto::log::Level::notice, __VA_ARGS__)
#define TTO_DEBUG(...) ::tto::log::write(::tto::log::Level::debug, __VA_ARGS__)
