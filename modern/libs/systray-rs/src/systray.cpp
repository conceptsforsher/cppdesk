// SPDX-License-Identifier: AGPL-3.0-only
// systray.cpp — shared logic for Application and EventQueue (libs/systray-rs/src/lib.rs).
#include <systray/systray.hpp>

#include <utility>

namespace systray {

void EventQueue::push(SystrayEvent ev) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_) return;
        queue_.push_back(ev);
    }
    cv_.notify_one();
}

void EventQueue::close() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
    }
    cv_.notify_all();
}

bool EventQueue::is_closed() const {
    std::lock_guard<std::mutex> lock(mu_);
    return closed_;
}

std::optional<SystrayEvent> EventQueue::pop_timeout(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, timeout, [this]() { return closed_ || !queue_.empty(); });
    if (!queue_.empty()) {
        SystrayEvent ev = queue_.front();
        queue_.pop_front();
        return ev;
    }
    return std::nullopt;
}

std::optional<SystrayEvent> EventQueue::pop() {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait(lock, [this]() { return closed_ || !queue_.empty(); });
    if (!queue_.empty()) {
        SystrayEvent ev = queue_.front();
        queue_.pop_front();
        return ev;
    }
    return std::nullopt;
}

Application::Application(std::unique_ptr<PlatformWindow> window, std::shared_ptr<EventQueue> queue)
    : window_(std::move(window)), queue_(std::move(queue)) {}

Application Application::create() {
    auto queue = std::make_shared<EventQueue>();
    auto win = PlatformWindow::create(queue);
    return Application(std::move(win), std::move(queue));
}

Application::~Application() {
    if (window_) {
        try {
            shutdown();
        } catch (...) {
        }
    }
}

void Application::set_timer(std::chrono::milliseconds interval, Callback callback) {
    timer_ = std::make_pair(interval, std::move(callback));
}

uint32_t Application::add_menu_item(const std::string& item_name, Callback callback) {
    const uint32_t idx = menu_idx_;
    window_->add_menu_entry(idx, item_name);
    callbacks_[idx] = std::move(callback);
    ++menu_idx_;
    return idx;
}

void Application::remove_menu_item(uint32_t pos) {
    window_->remove_menu_entry(pos);
    callbacks_.erase(pos);
}

uint32_t Application::add_menu_separator() {
    const uint32_t idx = menu_idx_;
    window_->add_menu_separator(idx);
    ++menu_idx_;
    return idx;
}

void Application::set_icon_from_file(const std::string& file) {
    window_->set_icon_from_file(file);
}

void Application::set_icon_from_resource(const std::string& resource) {
    window_->set_icon_from_resource(resource);
}

void Application::set_icon_from_buffer(const uint8_t* buffer, size_t len, uint32_t width,
                                       uint32_t height) {
    window_->set_icon_from_buffer(buffer, len, width, height);
}

void Application::set_tooltip(const std::string& tooltip) {
    window_->set_tooltip(tooltip);
}

void Application::shutdown() {
    quit_requested_ = true;
    if (queue_) {
        queue_->close();
    }
    if (window_) {
        window_->shutdown();
    }
}

void Application::quit() {
    quit_requested_ = true;
    if (queue_) {
        queue_->close();
    }
    if (window_) {
        window_->quit();
    }
}

void Application::post_menu_event(uint32_t menu_index) {
    if (queue_) {
        queue_->push(SystrayEvent{menu_index});
    }
}

void Application::wait_for_message() {
    while (!quit_requested_) {
        std::optional<SystrayEvent> msg;
        if (timer_) {
            msg = queue_->pop_timeout(timer_->first);
            if (!msg && queue_->is_closed()) {
                break;
            }
        } else {
            msg = queue_->pop();
            if (!msg) {
                quit();
                break;
            }
        }
        if (msg) {
            auto it = callbacks_.find(msg->menu_index);
            if (it != callbacks_.end()) {
                Callback cb = std::move(it->second);
                callbacks_.erase(it);
                cb(*this);
                if (!quit_requested_) {
                    callbacks_.emplace(msg->menu_index, std::move(cb));
                }
            }
        } else if (timer_) {
            auto t = std::move(*timer_);
            timer_.reset();
            t.second(*this);
            if (!quit_requested_ && !timer_) {
                timer_ = std::move(t);
            }
        }
    }
}

}  // namespace systray
