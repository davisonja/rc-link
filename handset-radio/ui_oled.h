// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Status display on the board's OLED. Reads link state; controls nothing.
#pragma once

void uiBegin();
// Shows a message straight away (errors, mode changes).
void uiMessage(const char* heading, const char* line1 = "",
               const char* line2 = "", const char* line3 = "");
// Call from loop(); redraws at most ten times a second.
void uiUpdate();
