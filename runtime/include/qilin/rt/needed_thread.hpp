// A thread the program can't do without. The system can refuse one for a moment (memory short, a
// limit of the user's reached), and std::thread then throws, which ended the game: asked for again
// for up to two seconds before that. `body` can be copied: it is given again.
#pragma once

#include <chrono>
#include <system_error>
#include <thread>

namespace qilin::rt {

template <class F>
std::thread needed_thread(const F& body) {
    for (int tries = 0;; ++tries) {
        try {
            return std::thread(body);
        } catch (const std::system_error&) {
            if (tries == 40) throw;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

}  // namespace qilin::rt
