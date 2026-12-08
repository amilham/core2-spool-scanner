// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "SleepFake.h"
class TagReader {
public:
    bool suspend(std::string& error) {
        sleepFake.events.push_back("reader-suspend");
        if (!sleepFake.readerOk) error = "reader failed";
        return sleepFake.readerOk;
    }
};
