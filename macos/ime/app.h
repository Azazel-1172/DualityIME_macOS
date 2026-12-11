// What the input method's process shares: the engine (loaded once, after the process starts), the 中／英 mode, and
// where its files are.
#pragma once
#include <memory>
#include <string>

#include "frontend.h"
#include "host.h"

namespace sz::mac {

struct App {
    std::unique_ptr<EngineHost> host;  // null until loaded (keys go to the app until then)
    ImeMode mode;                      // 中／英 and the Japanese side (日文 #36), for every text field
    bool ours_selected = false;        // this input method was the selected one when last checked
    bool just_switched = false;        // ...and macOS said it became the selected one since (開啟時的模式 applies)
    std::string data_dir, user_dir;
};

App& app();
// loads the engine on another thread; every input controller gets it when it is ready
void start_engine();
void take_loaded_engine();  // (on the main queue: the engine just loaded, to every input controller)

}  // namespace sz::mac
