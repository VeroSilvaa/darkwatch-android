#pragma once
// The tools used to debug co-op over adb (scripted pads and commands read from files in the Darkwatch folder, message
// traces, frame dumps). Compiled in only where a local file src/common/debug_tools_on.h exists; it is never committed,
// so a published build has none of them.
#if __has_include("debug_tools_on.h")
inline constexpr bool kDebugTools = true;
#else
inline constexpr bool kDebugTools = false;
#endif
