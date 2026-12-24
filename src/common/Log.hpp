#pragma once

#include <string_view>

namespace detroitvr::log {

enum class Level { Info, Warning, Error };

// Only the stock renderer opts in. Startup, the launcher and other
// renderers retain synchronous logging.
bool start_stock_writer() noexcept;
bool stop_stock_writer() noexcept;
void write(Level level, std::string_view message);

} // namespace detroitvr::log
