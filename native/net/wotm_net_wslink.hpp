// ABOUTME: A WebSocket connection over a non-blocking TCP socket: the server side (accepted, answers the browser's handshake) and a
// ABOUTME: client side (native tests and tools). Text messages are lobby lines (LineLink); binary messages are match packets.
#pragma once

#include "wotm_net_sendlag.hpp"
#include "wotm_net_socket.hpp"
#include "wotm_net_ws.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <random>
#include <string>
#include <vector>

namespace wotm_net
{
    class WsLink : public LineLink
    {
    public:
        // client side: connect() opens it
        WsLink() = default;
        // server side: an accepted connection; pump() answers the handshake, then path() says what it is for
        explicit WsLink(LineSocket accepted) : sock_(std::move(accepted)), server_(true), parser_(true), acceptedAt_(std::chrono::steady_clock::now()) {}
        // when the server accepted it (its handshake must be done within the server's handshakeMs)
        std::chrono::steady_clock::time_point acceptedAt() const { return acceptedAt_; }

        // ws://host:port/path; waits up to `timeoutMs` for the server's answer
        bool connect(const std::string &url, int timeoutMs, std::string &err, const std::string &extraHeaders = {})
        {
            const std::string scheme = "ws://";
            if (url.compare(0, scheme.size(), scheme) != 0)
                return err = "only ws:// URLs are supported natively: " + url, false;
            const size_t slash = url.find('/', scheme.size());
            const std::string hostPort = url.substr(scheme.size(), slash == std::string::npos ? std::string::npos : slash - scheme.size());
            const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
            const size_t colon = hostPort.rfind(':');
            const std::string host = colon == std::string::npos ? hostPort : hostPort.substr(0, colon);
            const uint16_t port = colon == std::string::npos ? 80 : static_cast<uint16_t>(std::atoi(hostPort.c_str() + colon + 1));
            if (!sock_.connect(host, port, timeoutMs))
                return err = "could not connect to " + hostPort, false;
            uint8_t nonce[16];
            std::random_device rd;
            for (uint8_t &b : nonce)
                b = static_cast<uint8_t>(rd());
            const std::string key = ws::base64(nonce, sizeof nonce);
            const std::string req = ws::handshakeRequest(hostPort, path, key, extraHeaders);
            if (!sock_.sendBytes(req.data(), req.size()))
                return err = "could not send the WebSocket request", false;
            std::string head;
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            while (head.find("\r\n\r\n") == std::string::npos)
            {
                const bool alive = sock_.pump();
                head += sock_.takeReceived();
                if (head.find("\r\n\r\n") != std::string::npos)
                    break;
                if (!alive || std::chrono::steady_clock::now() >= until || head.size() > kMaxHead)
                {
                    sock_.close();
                    return err = "no WebSocket answer from " + hostPort, false;
                }
                sock_.waitReadable(20);
            }
            const size_t end = head.find("\r\n\r\n");
            const auto accept = ws::header(std::string_view(head).substr(0, end + 2), "Sec-WebSocket-Accept");
            if (head.compare(0, 12, "HTTP/1.1 101") != 0 || !accept || *accept != ws::acceptKey(key))
            {
                sock_.close();
                return err = "the server refused the WebSocket: " + head.substr(0, head.find("\r\n")), false;
            }
            path_ = path;
            ready_ = true;
            const std::string rest = head.substr(end + 4);
            parser_.feed(reinterpret_cast<const uint8_t *>(rest.data()), rest.size());
            return true;
        }

        bool open() const override { return sock_.open(); }
        // the handshake is done (a server-side link before that has no path yet)
        bool ready() const { return ready_; }
        const std::string &path() const { return path_; }
        // the browser's User-Agent from the handshake (empty for a client that sent none)
        const std::string &userAgent() const { return userAgent_; }
        // the client's address from the handshake's proxy headers (empty when there are none); only meaningful when the TCP peer is the proxy
        const std::string &forwardedAddress() const { return forwardedAddress_; }
        // the client's country from the handshake (Cloudflare's CF-IPCountry; empty when there is none)
        const std::string &country() const { return country_; }
        // the hostname the client asked for (Host, lower case, no port; empty when there is none)
        const std::string &host() const { return host_; }
        // server side: the TCP peer's address, kept for the server's own use
        void setPeerIp(std::string ip) { peerIp_ = std::move(ip); }
        const std::string &peerIp() const { return peerIp_; }

        bool pump() override
        {
            // frames already received are still read once the socket closed (a refusal and its close frame can come with the handshake's
            // answer, which connect() reads)
            const bool open = sock_.open();
            if (!open && !ready_)
                return false;
            const bool alive = open && sock_.pump();
            const std::string in = open ? sock_.takeReceived() : std::string();
            if (closing_)   // draining peer bytes until EOF after closeGracefully(): ignore further frames
                return alive && sock_.open();
            if (!ready_)
            {
                head_ += in;
                const size_t end = head_.find("\r\n\r\n");
                if (end == std::string::npos)
                {
                    if (head_.size() > kMaxHead)
                        return fail("a handshake over 8 KB");
                    return alive;
                }
                const auto h = ws::parseHandshake(std::string_view(head_).substr(0, end + 2));
                if (!h)
                {
                    const std::string no = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
                    sock_.sendBytes(no.data(), no.size());
                    return fail("a malformed handshake");
                }
                const std::string answer = ws::handshakeAnswer(h->key);
                if (!sock_.sendBytes(answer.data(), answer.size()))
                    return fail("its handshake answer could not be sent");
                path_ = h->path;
                userAgent_ = h->userAgent;
                forwardedAddress_ = h->clientAddress;
                country_ = h->country;
                host_ = h->host;
                ready_ = true;
                const std::string rest = head_.substr(end + 4);
                head_.clear();
                parser_.feed(reinterpret_cast<const uint8_t *>(rest.data()), rest.size());
            }
            else
                parser_.feed(reinterpret_cast<const uint8_t *>(in.data()), in.size());
            ws::Frame f;
            for (;;)
            {
                const ws::FrameParser::Result r = parser_.next(f);
                if (r == ws::FrameParser::Result::NeedMore)
                    break;
                if (r == ws::FrameParser::Result::Error)
                    return fail("a malformed frame");
                switch (f.opcode)
                {
                case ws::kText:
                    lines_.emplace_back(f.payload.begin(), f.payload.end());
                    break;
                case ws::kBinary:
                    packets_.push_back(std::move(f.payload));
                    break;
                case ws::kPing:
                    sendFrame(ws::kPong, f.payload.data(), f.payload.size());
                    break;
                case ws::kPong:
                    if (f.payload.size() == 8)
                    {
                        uint64_t sent = 0;
                        for (uint8_t b : f.payload)
                            sent = sent << 8 | b;
                        const uint64_t now = micros();
                        // a pace ping (right after a frame) measures that frame on the wire, not the link: it times only the lag
                        const auto pace = std::find(pacePings_.begin(), pacePings_.end(), sent);
                        if (pace != pacePings_.end())
                            pacePings_.erase(pacePings_.begin(), pace + 1);
                        else if (now >= sent)
                        {
                            rttMs_ = static_cast<uint32_t>((now - sent + 500) / 1000);
                            measured_ = true;
                            ++pongs_;
                            lastPongSentUs_ = sent;
                        }
                        lag_.pongBack(sent, now);
                    }
                    break;
                case ws::kClose:
                    noteClose(f.payload.size() >= 2 ? "the page closed it (code " + std::to_string(f.payload[0] << 8 | f.payload[1]) + ")"
                                                    : std::string("the page closed it (no code)"));
                    sendFrame(ws::kClose, nullptr, 0);
                    sock_.close();
                    return false;
                default:
                    break;
                }
            }
            if (!alive)
                noteClose("the connection ended without a close frame");
            return alive && sock_.open();
        }

        bool nextLine(std::string &line) override
        {
            if (lines_.empty())
                return false;
            line = std::move(lines_.front());
            lines_.pop_front();
            if (!line.empty() && line.back() == '\n')
                line.pop_back();
            return true;
        }

        bool sendLine(const std::string &line) override { return ready_ && !closing_ && sendFrame(ws::kText, reinterpret_cast<const uint8_t *>(line.data()), line.size()); }

        void waitReadable(int ms) override { sock_.waitReadable(ms); }
        SocketHandle handle() const override { return sock_.handle(); }

        bool nextPacket(std::vector<uint8_t> &packet)
        {
            if (packets_.empty())
                return false;
            packet = std::move(packets_.front());
            packets_.pop_front();
            return true;
        }

        bool sendPacket(const std::vector<uint8_t> &packet) { return ready_ && !closing_ && sendFrame(ws::kBinary, packet.data(), packet.size()); }
        // what still waits to go out (a link the server accepted queues its sends)
        size_t queued() const { return sock_.queued(); }

        // a ping carrying the send time; the pong gives rttMs() (the server measures each browser this way, for the input delay)
        void ping() override { sendPing(SendLag::Mark::Plain); }
        // a ping right after a frame: its pong says when the other end has read the frame (lateUs), and leaves rttMs alone; `clean`: one
        // before a frame, with nothing of ours on the way (SendLag::Next::PingFirst)
        void pacePing(bool clean = false)
        {
            sendPing(clean ? SendLag::Mark::Clean : SendLag::Mark::AfterData);
            pacePings_.push_back(lag_.lastSentUs());
            if (pacePings_.size() > SendLag::kMaxOut)
                pacePings_.pop_front();
        }
        uint32_t rttMs() const { return rttMs_; }
        // how late what this connection already carries is, past its base round trip (from its pings: SendLag)
        uint64_t lateUs() const { return lag_.lateUs(micros()); }
        uint64_t lagBaseUs() const { return lag_.baseUs(); }   // the base round trip lateUs counts from
        // whether a new frame may go now, by how late what it carries may be (SendLag::next)
        SendLag::Next nextFrame(uint64_t lateBudgetUs) const { return lag_.next(micros(), lateBudgetUs); }
        // the pongs that came back, and when the last one's ping was sent (micros())
        uint64_t pongs() const { return pongs_; }
        uint64_t lastPongSentUs() const { return lastPongSentUs_; }
        int pingMs() const override { return measured_ ? static_cast<int>(rttMs_) : -1; }

        // Sends the WebSocket Close frame and shuts down writing (TCP FIN once flushed), keeping the socket open so pump() drains
        // incoming bytes (such as an in-flight Pong) until peer EOF instead of closing with unread data (which sends TCP RST on Windows
        // and discards an unread Reject frame on the client).
        void closeGracefully()
        {
            if (closing_ || !sock_.open())
                return;
            noteClose("this side closed it");
            if (ready_)
                sendFrame(ws::kClose, nullptr, 0);
            closing_ = true;
            sock_.shutdownWrite();
        }
        bool closing() const { return closing_; }

        void close()
        {
            noteClose("this side closed it");
            if (sock_.open() && ready_ && !closing_)
                sendFrame(ws::kClose, nullptr, 0);
            closing_ = false;
            sock_.close();
        }
        // why the link closed, once it has (empty while it is open): the server logs it with the player's name
        std::string closeWhy() const override { return closeWhy_; }

    private:
        static constexpr size_t kMaxHead = 8192;

        static uint64_t micros()
        {
            return static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        bool sendFrame(uint8_t opcode, const uint8_t *data, size_t n)
        {
            const std::vector<uint8_t> f = ws::encode(opcode, data, n, !server_);
            const bool open = sock_.open();
            if (sock_.sendBytes(f.data(), f.size()))
                return true;
            if (open)   // LineSocket::sendBytes gives up after 2 s of a full send buffer (a server's link: past 1 MB queued), or on a socket error
                noteClose("a send failed (the other side read nothing for too long, or the connection broke)");
            return false;
        }

        // the first reason sticks: what follows it (the answering close frame, the socket's end) is its consequence
        void noteClose(std::string why)
        {
            if (closeWhy_.empty())
                closeWhy_ = std::move(why);
        }

        bool fail(const char *why)
        {
            noteClose(why);
            sock_.close();
            return false;
        }

        LineSocket sock_;
        bool server_ = false, ready_ = false, closing_ = false;
        ws::FrameParser parser_{false};
        std::string head_, path_, userAgent_, forwardedAddress_, country_, host_, peerIp_;
        std::deque<std::string> lines_;
        std::deque<std::vector<uint8_t>> packets_;
        std::chrono::steady_clock::time_point acceptedAt_{};
        std::string closeWhy_;
        uint32_t rttMs_ = 0;
        SendLag lag_;   // its pings and pongs: how late what it carries is
        std::deque<uint64_t> pacePings_;   // the send times of the pace pings not answered yet
        uint64_t lastPingUs_ = 0;   // the last ping's send time (each next one is later)

        void sendPing(SendLag::Mark mark)
        {
            const uint64_t now = std::max(micros(), lastPingUs_ + 1);   // always rising: each ping's pong names it alone (SendLag)
            lastPingUs_ = now;
            uint8_t b[8];
            for (int i = 0; i < 8; ++i)
                b[i] = static_cast<uint8_t>(now >> ((7 - i) * 8));
            sendFrame(ws::kPing, b, sizeof b);
            lag_.pingSent(now, mark);
        }
        uint64_t pongs_ = 0, lastPongSentUs_ = 0;
        bool measured_ = false;
    };
}
