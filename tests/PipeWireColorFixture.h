/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <spa/param/video/color.h>

namespace TrophyTest {

// Stable SPA wire IDs from PipeWire's spa/param/video/color.h. Older SDKs
// (including Ubuntu 24.04's PipeWire 1.0.5) lack the names, but must still
// reject these values received from a newer producer. Do not skip that coverage
// or define macros with upstream enum names.
inline constexpr auto spaTransferPq =
    static_cast<spa_video_transfer_function>(14);
inline constexpr auto spaTransferHlg =
    static_cast<spa_video_transfer_function>(15);

// CMake checks the actual headers rather than testing enum names with #ifdef
// (enum constants are not macros) or assuming a distribution's version.
#ifdef TROPHY_TEST_HAVE_SPA_HDR_TRANSFERS
static_assert(spaTransferPq == SPA_VIDEO_TRANSFER_SMPTE2084);
static_assert(spaTransferHlg == SPA_VIDEO_TRANSFER_ARIB_STD_B67);
#endif

} // namespace TrophyTest
