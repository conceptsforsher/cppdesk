// clipboard_service.cpp — full implementation of src/server/clipboard_service.rs (step 20).
#include <rustdesk/clipboard_service.hpp>

#include <mutex>
#include <optional>

namespace rustdesk::clipboard_service {
namespace {

struct State {
    std::optional<ClipboardContext> ctx;
    bool initialized = false;

    State() {
        try {
            ctx.emplace(ClipboardContext::create());
        } catch (const std::exception&) {
            // Without a display, the service safely idles (upstream parity).
        }
    }

    void reset() {
        {
            std::lock_guard<std::mutex> lock(content_lock());
            shared_content().clear();
        }
        initialized = false;
    }
};

void run(GenericService sp, State& state) {
    if (!state.ctx) {
        return;
    }
    if (auto msg = check_clipboard(*state.ctx, nullptr)) {
        if (!state.initialized) {
            state.initialized = true;
            // Ignore clipboard content that existed before the service started.
            return;
        }
        sp.send(*msg);
    }
}

}  // namespace

GenericService create() {
    GenericService sp(kName, false);
    sp.repeat<State>(kIntervalMs, run);
    return sp;
}

}  // namespace rustdesk::clipboard_service
