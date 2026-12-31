#pragma once

#include "sim/Protocol.h"

#include <optional>

namespace Ui
{
class Layout;
}

namespace FirstFlight
{
// Between Begin and End. No answer leaves the offer on screen. An answer with an
// empty system asks the host to choose, just like --start random.
std::optional<Proto::ChooseStart> Choices(Ui::Layout& layout, const Proto::Starts& starts);
}  // namespace FirstFlight
