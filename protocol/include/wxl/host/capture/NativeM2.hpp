/// Binary codec functions for the native Vulkan M2 capture stream chunks.
/// Includes NativeM2Types.hpp so callers need only include this header.
/// The codecs are in NativeM2Instances.hpp (model registration, instances, draw, clear) and NativeM2SlotState.hpp
/// (per-slot state), with their shared helpers in NativeM2Encoding.hpp.

#pragma once

#include "wxl/host/capture/NativeM2Encoding.hpp"
#include "wxl/host/capture/NativeM2Instances.hpp"
#include "wxl/host/capture/NativeM2SlotState.hpp"
#include "wxl/host/capture/NativeM2Types.hpp"
