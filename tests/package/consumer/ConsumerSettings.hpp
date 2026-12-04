// The settings of the dummy extension (Extension.cpp).

#pragma once

#include <wxl/Annotate.hpp>

struct WXL_SETTINGS("Consumer") ConsumerSettings
{
    /// A switch the extension logs.
    WXL_SETTING() bool Enabled = true;
};
