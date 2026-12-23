// ABOUTME: How a match client reaches the server: ENet over UDP (native builds) or WebSocket (the browser version, which can't open UDP
// ABOUTME: sockets; also native, for tests). MatchClient sends and receives the same encoded messages through either one.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace wotm_net
{
    struct TransportEvent
    {
        enum class Kind
        {
            Connected,
            Message,
            Closed
        };
        Kind kind = Kind::Closed;
        std::vector<uint8_t> data;   // Message: one encoded protocol message
    };

    class Transport
    {
    public:
        virtual ~Transport() = default;
        // starts connecting (it completes in poll, with Connected or Closed)
        virtual bool open(const std::string &host, uint16_t port, std::string &err) = 0;
        virtual void send(uint8_t channel, const std::vector<uint8_t> &data, bool reliable) = 0;
        // the next event, waiting up to `waitMs` for one; false if none arrived
        virtual bool poll(TransportEvent &ev, int waitMs) = 0;
        virtual uint32_t rttMs() const = 0;
        // nothing sent reliably waits to leave (a sender of big messages sends the next only then); a transport that cannot tell: true
        virtual bool drained() const { return true; }
        // everything sent arrives in the order it was sent, on every channel (one stream: a WebSocket), so a message the other side has
        // acknowledged proves every one sent before it arrived too
        virtual bool ordered() const { return false; }
        // tests: which of the server's pings this side answers (0 every one, 1 none, 2 the newest of those that came together); only a
        // WebSocket has them
        virtual void setPingAnswer(int) {}
        // leaves politely (the server sees the player go at once) and frees everything
        virtual void close() = 0;
    };

    // ws://... or wss://... = WebSocket (in the browser, the page's WebSocket); anything else = ENet to host:port
    bool isWebSocketAddress(const std::string &host);
    // WOTM_NET into what MatchClient takes: host and port for ENet ("host" alone means the default port); a WebSocket URL stays whole
    void splitServerAddress(const std::string &addr, std::string &host, uint16_t &port);
    std::unique_ptr<Transport> makeTransport(const std::string &host);
}
