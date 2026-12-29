// SPDX-License-Identifier: AGPL-3.0-only
// macos.cpp — Native Cocoa (NSStatusBar / NSStatusItem / NSMenu) implementation
// for libs/systray-rs via Objective-C runtime dispatch (1:1 with api/cocoa/mod.rs).
#include <systray/systray.hpp>

#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace systray {

namespace {

using MsgSendId = id (*)(id, SEL);
using MsgSendIdObj = id (*)(id, SEL, id);
using MsgSendIdDbl = id (*)(id, SEL, double);
using MsgSendVoidObj = void (*)(id, SEL, id);
using MsgSendVoidInt = void (*)(id, SEL, long);
using MsgSendIdStr = id (*)(id, SEL, const char*);
using MsgSendIdItem = id (*)(id, SEL, id, SEL, id);
using MsgSendLong = long (*)(id, SEL);

id nsstring(const std::string& s) {
    Class cls = objc_getClass("NSString");
    auto fn = reinterpret_cast<MsgSendIdStr>(objc_msgSend);
    return fn(reinterpret_cast<id>(cls), sel_registerName("stringWithUTF8String:"), s.c_str());
}

std::mutex g_cocoa_mu;
std::unordered_map<id, std::shared_ptr<EventQueue>> g_cocoa_queues;

void cocoa_menu_action(id self, SEL /*_cmd*/, id sender) {
    const auto tag = reinterpret_cast<MsgSendLong>(objc_msgSend)(sender, sel_registerName("tag"));
    std::shared_ptr<EventQueue> q;
    {
        std::lock_guard<std::mutex> lk(g_cocoa_mu);
        auto it = g_cocoa_queues.find(self);
        if (it != g_cocoa_queues.end()) q = it->second;
    }
    if (q) q->push(SystrayEvent{static_cast<uint32_t>(tag)});
}

Class ensure_target_class() {
    static Class cls = nullptr;
    if (cls) return cls;
    cls = objc_allocateClassPair(objc_getClass("NSObject"), "CppDeskSystrayTarget", 0);
    class_addMethod(cls, sel_registerName("onMenuItemClicked:"),
                    reinterpret_cast<IMP>(cocoa_menu_action), "v@:@");
    objc_registerClassPair(cls);
    return cls;
}

class CocoaPlatformWindow final : public PlatformWindow {
public:
    explicit CocoaPlatformWindow(std::shared_ptr<EventQueue> queue) : queue_(std::move(queue)) {
        auto send_id = reinterpret_cast<MsgSendId>(objc_msgSend);
        auto send_dbl = reinterpret_cast<MsgSendIdDbl>(objc_msgSend);
        auto send_void_obj = reinterpret_cast<MsgSendVoidObj>(objc_msgSend);

        Class bar_cls = objc_getClass("NSStatusBar");
        id bar = send_id(reinterpret_cast<id>(bar_cls), sel_registerName("systemStatusBar"));
        status_item_ = send_dbl(bar, sel_registerName("statusItemWithLength:"), -1.0);
        if (status_item_) send_id(status_item_, sel_registerName("retain"));

        Class menu_cls = objc_getClass("NSMenu");
        menu_ = send_id(send_id(reinterpret_cast<id>(menu_cls), sel_registerName("alloc")),
                        sel_registerName("init"));

        Class target_cls = ensure_target_class();
        target_ = send_id(send_id(reinterpret_cast<id>(target_cls), sel_registerName("alloc")),
                          sel_registerName("init"));
        {
            std::lock_guard<std::mutex> lk(g_cocoa_mu);
            g_cocoa_queues[target_] = queue_;
        }
        if (status_item_ && menu_) {
            send_void_obj(status_item_, sel_registerName("setMenu:"), menu_);
        }
    }

    ~CocoaPlatformWindow() override { shutdown(); }

    void add_menu_entry(uint32_t item_idx, const std::string& item_name) override {
        if (!menu_) return;
        auto send_id = reinterpret_cast<MsgSendId>(objc_msgSend);
        auto send_init = reinterpret_cast<MsgSendIdItem>(objc_msgSend);
        auto send_void_obj = reinterpret_cast<MsgSendVoidObj>(objc_msgSend);
        auto send_void_int = reinterpret_cast<MsgSendVoidInt>(objc_msgSend);

        Class item_cls = objc_getClass("NSMenuItem");
        id item = send_init(send_id(reinterpret_cast<id>(item_cls), sel_registerName("alloc")),
                            sel_registerName("initWithTitle:action:keyEquivalent:"),
                            nsstring(item_name), sel_registerName("onMenuItemClicked:"),
                            nsstring(""));
        send_void_obj(item, sel_registerName("setTarget:"), target_);
        send_void_int(item, sel_registerName("setTag:"), static_cast<long>(item_idx));
        send_void_obj(menu_, sel_registerName("addItem:"), item);
        items_[item_idx] = item;
    }

    void remove_menu_entry(uint32_t item_idx) override {
        auto it = items_.find(item_idx);
        if (it == items_.end() || !menu_) return;
        reinterpret_cast<MsgSendVoidObj>(objc_msgSend)(menu_, sel_registerName("removeItem:"),
                                                       it->second);
        items_.erase(it);
    }

    void add_menu_separator(uint32_t item_idx) override {
        if (!menu_) return;
        id sep = reinterpret_cast<MsgSendId>(objc_msgSend)(
            reinterpret_cast<id>(objc_getClass("NSMenuItem")), sel_registerName("separatorItem"));
        reinterpret_cast<MsgSendVoidObj>(objc_msgSend)(menu_, sel_registerName("addItem:"), sep);
        items_[item_idx] = sep;
    }

    void set_icon_from_file(const std::string& file) override {
        if (!status_item_) return;
        id img = reinterpret_cast<MsgSendIdObj>(objc_msgSend)(
            reinterpret_cast<MsgSendId>(objc_msgSend)(
                reinterpret_cast<id>(objc_getClass("NSImage")), sel_registerName("alloc")),
            sel_registerName("initByReferencingFile:"), nsstring(file));
        if (img) {
            id btn = reinterpret_cast<MsgSendId>(objc_msgSend)(status_item_,
                                                               sel_registerName("button"));
            if (btn) {
                reinterpret_cast<MsgSendVoidObj>(objc_msgSend)(btn, sel_registerName("setImage:"),
                                                               img);
            }
        }
    }

    void set_icon_from_resource(const std::string& resource) override {
        set_icon_from_file(resource);
    }

    void set_icon_from_buffer(const uint8_t* /*buffer*/, size_t /*len*/, uint32_t /*width*/,
                              uint32_t /*height*/) override {}

    void set_tooltip(const std::string& tooltip) override {
        if (!status_item_) return;
        id btn = reinterpret_cast<MsgSendId>(objc_msgSend)(status_item_, sel_registerName("button"));
        if (btn) {
            reinterpret_cast<MsgSendVoidObj>(objc_msgSend)(btn, sel_registerName("setToolTip:"),
                                                           nsstring(tooltip));
        }
    }

    void shutdown() override {
        if (target_) {
            std::lock_guard<std::mutex> lk(g_cocoa_mu);
            g_cocoa_queues.erase(target_);
            target_ = nullptr;
        }
        if (status_item_) {
            id bar = reinterpret_cast<MsgSendId>(objc_msgSend)(
                reinterpret_cast<id>(objc_getClass("NSStatusBar")),
                sel_registerName("systemStatusBar"));
            reinterpret_cast<MsgSendVoidObj>(objc_msgSend)(bar, sel_registerName("removeStatusItem:"),
                                                           status_item_);
            status_item_ = nullptr;
        }
        menu_ = nullptr;
        items_.clear();
        if (queue_) queue_->close();
    }

    void quit() override { shutdown(); }

private:
    std::shared_ptr<EventQueue> queue_;
    id status_item_ = nullptr;
    id menu_ = nullptr;
    id target_ = nullptr;
    std::unordered_map<uint32_t, id> items_;
};

}  // namespace

std::unique_ptr<PlatformWindow> PlatformWindow::create(std::shared_ptr<EventQueue> queue) {
    return std::make_unique<CocoaPlatformWindow>(std::move(queue));
}

}  // namespace systray
#endif
