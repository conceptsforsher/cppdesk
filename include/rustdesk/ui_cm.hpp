// ui_cm.hpp — перевод src/ui/cm.rs (менеджер входящих подключений, _cm и _pa IPC, step 22).
#pragma once

#include <rustdesk/ipc.hpp>

#include <hbb_common/fs.hpp>
#include <hbb_common/mpsc.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rustdesk::ui {

// Абстрактный интерфейс отображения менеджера подключений (GTK3 или тестовый mock).
class CmView {
public:
    virtual ~CmView() = default;
    virtual void add_connection(int32_t id, bool is_file_transfer, const std::string& port_forward,
                                const std::string& peer_id, const std::string& name,
                                bool authorized, bool keyboard, bool clipboard, bool audio) = 0;
    virtual void remove_connection(int32_t id) = 0;
    virtual void new_message(int32_t id, const std::string& text) = 0;
    virtual void reset_click_callback(int64_t ms) = 0;
    virtual void awake() {}
};

// Контроллер ConnectionManager (src/ui/cm.rs parity).
class ConnectionManager : public std::enable_shared_from_this<ConnectionManager> {
public:
    static std::shared_ptr<ConnectionManager> create(std::shared_ptr<CmView> view = nullptr);

    ~ConnectionManager();

    void set_view(std::shared_ptr<CmView> view);

    // Запускает IPC-слушатель (по умолчанию "_cm") и на Linux поток захвата аудио "_pa".
    void start_background(const std::string& cm_postfix = "_cm", bool enable_pa = true,
                          const std::string& pa_postfix = "_pa");
    void stop();

    // Методы UI-управления (cm.rs dispatch_script_call parity).
    std::string get_icon() const;
    void check_click_time(int32_t id);
    void switch_permission(int32_t id, const std::string& name, bool enabled);
    void close(int32_t id);
    void send_msg(int32_t id, const std::string& text);
    void authorize(int32_t id);
    void exit_app();

    // Обслуживание одного IPC-клиента (публично для тестов и внутреннего цикла).
    void serve_ipc_client(ipc::Connection stream);

private:
    explicit ConnectionManager(std::shared_ptr<CmView> view);

    void add_connection(int32_t id, bool is_file_transfer, const std::string& port_forward,
                        const std::string& peer_id, const std::string& name, bool authorized,
                        bool keyboard, bool clipboard, bool audio,
                        hbb_common::mpsc::UnboundedSender<ipc::Data> tx);
    void remove_connection(int32_t id);
    void handle_data(int32_t id, const ipc::Data& data,
                     std::vector<hbb_common::TransferJob>& write_jobs, ipc::Connection& conn);

    static void read_dir_ipc(const std::string& dir, bool include_hidden, ipc::Connection& conn);
    static void remove_file_ipc(const std::string& path, int32_t id, int32_t file_num,
                                ipc::Connection& conn);
    static void create_dir_ipc(const std::string& path, int32_t id, ipc::Connection& conn);
    static void remove_dir_ipc(const std::string& path, int32_t id, bool recursive,
                               ipc::Connection& conn);
    static void send_proto(const hbb::Message& msg, ipc::Connection& conn);

    void ipc_loop(const std::string& postfix);
#if defined(__linux__)
    void pa_loop(const std::string& postfix);
#endif

    mutable std::shared_mutex mu_;
    std::shared_ptr<CmView> view_;
    std::unordered_map<int32_t, hbb_common::mpsc::UnboundedSender<ipc::Data>> senders_;
    std::atomic<bool> stop_{false};
    std::thread ipc_thread_;
#if defined(__linux__)
    std::thread pa_thread_;
#endif
};

}  // namespace rustdesk::ui
