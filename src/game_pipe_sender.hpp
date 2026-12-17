#pragma once

#include <Windows.h>
#include <cstddef>
#include <cstdint>

namespace link_ets2_nav {

class GamePipeSender {
public:
    enum class Connection { listening, connected, new_connection };
    enum class SendResult { written, offline, disconnected, too_large };
    static constexpr std::size_t max_message_size = 128 * 1024;

    explicit GamePipeSender(const wchar_t* name = LR"(\\.\pipe\LinkEts2Nav.Game)");
    ~GamePipeSender();
    GamePipeSender(const GamePipeSender&) = delete;
    GamePipeSender& operator=(const GamePipeSender&) = delete;

    // Call on the game thread before sending. A new connection can receive its initial state first.
    Connection poll_connection();
    SendResult send(const std::uint8_t* payload, std::size_t size);
    SendResult send(std::uint8_t type, const std::uint8_t* payload, std::size_t size);

private:
    void listen();

    HANDLE pipe_;
    bool connected_ = false;
};

}
