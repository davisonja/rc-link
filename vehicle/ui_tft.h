// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Status display on the board's TFT. Reads link and drive state; controls
// nothing.
#pragma once

void uiBegin();
void uiError(const char* message);
// Replaces the status display with a fixed notice (update mode).
void uiNotice(const char* heading, const char* line1, const char* line2,
              const char* line3);
// Progress bar under a notice. `permille` is how full to draw the bar.
void uiNoticeProgress(const char* text, unsigned permille);
// Call from loop(); redraws at most ten times a second.
void uiUpdate();
