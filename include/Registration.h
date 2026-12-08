// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <string>

// Pure validation/normalization. Caller supplies a recent physical capture and
// performs any optional tag write before committing the returned inventory JSON.
bool prepareRegistration(const std::string& capture, const std::string& payload,
                         std::string& record, std::string& openSpoolJson,
                         bool& writeTag, std::string& error);
