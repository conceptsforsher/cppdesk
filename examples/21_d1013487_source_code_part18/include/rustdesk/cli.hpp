// cli.hpp — перевод src/cli.rs и разбора аргументов --port-forward из src/main.rs
// (step 16, часть 13 d1013487).
//
// Предоставляет терминальную реализацию client::Interface (cli::Session),
// безопасный ввод пароля без эха (read_password_from_tty, аналог rpassword),
// разбор строки remote-id:local-port:remote-port[:remote-host] и запуск
// одиночного проброса порта start_one_port_forward.

#pragma once

#include <rustdesk/client.hpp>

#include <hbb_common/mpsc.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace rustdesk::cli {

using PasswordPrompt = std::function<std::string(const std::string& prompt)>;

// Чтение пароля с терминала без отображения символов (rpassword parity).
std::string read_password_from_tty(const std::string& prompt);

// Разобранные параметры CLI-флага -p / --port-forward.
struct PortForwardOptions {
    std::string remote_id;
    int32_t local_port = 0;
    std::string remote_host = "localhost";
    int32_t remote_port = 0;
};

// Формат: remote-id:local-port:remote-port[:remote-host].
// При ошибке возвращает nullopt и записывает текст сообщения в error_out.
std::optional<PortForwardOptions> parse_port_forward_arg(const std::string& spec,
                                                         std::string* error_out = nullptr);

// CLI-сессия (upstream cli::Session), реализующая client::Interface.
class Session : public Interface {
public:
    static std::shared_ptr<Session> create(const std::string& id,
                                           hbb_common::mpsc::UnboundedSender<Data> sender,
                                           PasswordPrompt prompt_fn = nullptr);

    void msgbox(const std::string& msgtype, const std::string& title,
                const std::string& text) override;
    bool handle_login_error(const std::string& err) override;
    void handle_peer_info(const hbb::PeerInfo& pi) override;
    void handle_hash(const hbb::Hash& hash, hbb_common::TcpFramedStream& peer) override;
    void handle_login_from_ui(const std::string& password, bool remember,
                              hbb_common::TcpFramedStream& peer) override;
    void handle_test_delay(const hbb::TestDelay& t, hbb_common::TcpFramedStream& peer) override;

    const std::string& id() const { return id_; }
    LoginPtr login_config() const { return lc_; }

private:
    Session(std::string id, hbb_common::mpsc::UnboundedSender<Data> sender,
            std::string password, PasswordPrompt prompt_fn);

    std::string id_;
    LoginPtr lc_;
    hbb_common::mpsc::UnboundedSender<Data> sender_;
    std::string password_;
    PasswordPrompt prompt_fn_;
};

// Запуск проброса одного порта (upstream cli::start_one_port_forward).
void start_one_port_forward(const std::string& id, int32_t port, const std::string& remote_host,
                            int32_t remote_port);

}  // namespace rustdesk::cli
