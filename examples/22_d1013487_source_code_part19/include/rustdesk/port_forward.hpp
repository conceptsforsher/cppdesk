// port_forward.hpp — перевод src/port_forward.rs (step 16, часть 13 d1013487).
//
// Локальный TCP-слушатель проброса портов (и режима RDP при port == 0):
// принимает входящие локальные соединения, открывает сессию к удаленному
// хосту через Client::start (или тестовый Connector), проводит логин через
// client::Interface, переводит оба потока в raw-режим и двунаправленно
// пересылает данные.

#pragma once

#include <rustdesk/client.hpp>

#include <hbb_common/mpsc.hpp>
#include <hbb_common/tcp.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace rustdesk::port_forward {

using Connector = std::function<hbb_common::TcpFramedStream(const std::string& id)>;

// Запуск клиента mstsc /v:localhost:<port> (upstream run_rdp).
void run_rdp(uint16_t port);

// Основная точка входа (upstream port_forward::listen).
// Слушает 0.0.0.0:<port>, обрабатывает DataClose и DataNewRdp из ui_receiver,
// а для каждого входящего соединения выполняет connect_and_login + run_forward.
void listen(const std::string& id, int32_t port, std::shared_ptr<Interface> interface,
            hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver);

// Расширенная версия с подменяемым коннектором и хуками для герmetic-тестов
// (по умолчанию listen() делегирует сюда с Client::start и run_rdp).
void listen_with_connector(const std::string& id, int32_t port,
                           std::shared_ptr<Interface> interface,
                           hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver,
                           Connector connector,
                           std::function<void(uint16_t)> on_listening = nullptr,
                           std::function<void(uint16_t)> on_rdp = nullptr);

// Двунаправленная пересылка raw-байт между локальным и удаленным сокетами
// до закрытия любой из сторон (upstream run_forward).
void run_forward(hbb_common::TcpFramedStream forward, hbb_common::TcpFramedStream stream);

}  // namespace rustdesk::port_forward
