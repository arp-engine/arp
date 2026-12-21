#include "core/encoding/binary_stream.h"
#include "network/http/client.h"
#include "network/http/message.h"
#include "network/http/server.h"
#include "network/http/session.h"
#include "network/io_service.h"
#include "network/socket.h"
#include "network/socket_runtime.h"
#include "network/transport.h"

#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using namespace arp;
using namespace arp::network;
using namespace std::chrono_literals;
using Socket = tcp::socket<ipv4>;
using core::encoding::BinaryReader;
using core::encoding::BinaryWriter;
constexpr unsigned maxSessions = 16;
constexpr unsigned maxSteps = 1000000;
constexpr unsigned trackEnd = 100;
constexpr unsigned snapshotBytes = 16;
constexpr StringView binaryType = "application/octet-stream";
constexpr StringView joinRoute = "/v1/join", moveRoute = "/v1/move", stateRoute = "/v1/state",
                     leaveRoute = "/v1/leave";

void require(bool ok, const char* diagnostic)
{
    if (!ok)
        throw std::runtime_error(diagnostic);
}

unsigned number(StringView text, unsigned maximum)
{
    unsigned v = 0;
    const auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, v);
    require(result.ec == std::errc{} && result.ptr == end && v && v <= maximum, "ARP-NET-ARGUMENT");
    return v;
}

// Room v1 has two slots. A socket owns its assigned slot; move messages never
// carry an identity or an absolute position. Only the host advances revision.
struct Room {
    unsigned revision = 0, online = 0;
    std::array<unsigned, 2> sequence{};
    std::array<unsigned, 2> x{25, 75};

    byte_buffer snapshot() const
    {
        BinaryWriter writer(snapshotBytes);
        writer.integer(1, 1);
        writer.integer(revision, 4);
        writer.integer(online, 1);
        for (unsigned i = 0; i < 2; ++i) {
            writer.integer(sequence[i], 4);
            writer.integer(x[i], 1);
        }
        return writer.take();
    }

    void update(const byte_buffer& bytes)
    {
        require(bytes.size() == snapshotBytes, "ARP-NET-SIZE");
        BinaryReader reader({bytes.data(), bytes.size()});
        require(reader.integer(1) == 1, "ARP-NET-VERSION");
        Room next;
        next.revision = reader.integer(4);
        next.online = reader.integer(1);
        require(next.revision >= revision && next.online <= 3, "ARP-NET-REVISION");
        unsigned moves = 0;
        for (unsigned i = 0; i < 2; ++i) {
            next.sequence[i] = reader.integer(4);
            next.x[i] = reader.integer(1);
            require(next.x[i] <= trackEnd && next.sequence[i] <= maxSteps
                    && next.sequence[i] >= sequence[i],
                "ARP-NET-SNAPSHOT");
            // Every accepted input moves exactly one cell. Snapshot polling can
            // skip moves, but cannot create displacement or change its parity.
            const auto steps = next.sequence[i] - sequence[i];
            const auto distance = next.x[i] >= x[i] ? next.x[i] - x[i] : x[i] - next.x[i];
            require(steps >= distance && (steps - distance) % 2 == 0, "ARP-NET-DISPLACEMENT");
            moves += steps;
        }
        // Each entry or departure changes one bit and consumes one revision.
        const unsigned flips = std::popcount(next.online ^ online);
        const unsigned delta = next.revision - revision;
        require(delta >= moves + flips && (delta - moves - flips) % 2 == 0
                && next.revision <= next.sequence[0] + next.sequence[1] + 2 * maxSessions
                        - std::popcount(next.online),
            "ARP-NET-REVISION");
        *this = next;
    }

    void disconnect(unsigned& slot)
    {
        if (!slot)
            return;
        online &= ~(1u << (slot - 1));
        slot = 0;
        ++revision;
    }

    const char* apply(unsigned& slot, const http::Request& request)
    {
        const auto route = request.target();
        const auto& body = request.body();
        const auto method = route == stateRoute ? http::Method::Get : http::Method::Post;
        if (request.method() != method
            || (!body.empty() && request.header("content-type") != binaryType))
            return "ARP-NET-ENVELOPE";
        if (route == joinRoute) {
            if (slot || body.size() != 1 || body[0] < 1 || body[0] > 2)
                return "ARP-NET-JOIN";
            const unsigned mask = 1u << (body[0] - 1);
            if (online & mask)
                return "ARP-NET-OCCUPIED";
            slot = body[0];
            online |= mask;
            ++revision;
            return nullptr;
        }
        if (!slot)
            return "ARP-NET-NOT-JOINED";
        if (route == stateRoute || route == leaveRoute) {
            if (!body.empty())
                return "ARP-NET-SIZE";
            if (route == leaveRoute)
                disconnect(slot);
            return nullptr;
        }
        if (route != moveRoute)
            return "ARP-NET-ROUTE";
        if (body.size() != 5)
            return "ARP-NET-SIZE";
        BinaryReader reader({body.data(), body.size()});
        const unsigned input = reader.integer(4), direction = reader.integer(1);
        const auto i = slot - 1;
        if (input != sequence[i] + 1 || input > maxSteps)
            return "ARP-NET-SEQUENCE";
        if (direction != 1 && direction != 2)
            return "ARP-NET-DIRECTION";
        if ((direction == 1 && !x[i]) || (direction == 2 && x[i] == trackEnd))
            return "ARP-NET-BOUNDARY";
        x[i] = direction == 1 ? x[i] - 1 : x[i] + 1;
        sequence[i] = input;
        ++revision;
        return nullptr;
    }

    void report() const
    {
        std::printf("{\"revision\":%u,\"online\":%u,\"sequence\":[%u,%u],\"x\":[%u,%u]}\n",
            revision,
            online,
            sequence[0],
            sequence[1],
            x[0],
            x[1]);
        std::fflush(stdout);
    }
};

http::Request message(StringView route, const byte_buffer& body = {})
{
    http::Request request;
    request.set_method(route == stateRoute ? http::Method::Get : http::Method::Post);
    request.set_target(route);
    request.add_header("Host", "localhost");
    if (!body.empty()) {
        request.add_header("Content-Type", binaryType);
        request.set_body(body);
    }
    return request;
}

http::Request movement(unsigned sequence, unsigned direction)
{
    BinaryWriter writer(5);
    writer.integer(sequence, 4);
    writer.integer(direction, 1);
    return message(moveRoute, writer.bytes());
}

// The console programs can wait between requests. A graphical host should
// dispatch each tick instead. The worker must join before any socket dies.
class Dispatcher final {
public:
    explicit Dispatcher(io_context& context)
        : context_(context), worker_([&context] {
              context.service()->run();
          })
    {}

    ~Dispatcher()
    {
        context_.shutdown();
        worker_.join();
    }

    template <class Done> void until(Done done, std::chrono::seconds timeout = 5s)
    {
        const auto end = std::chrono::steady_clock::now() + timeout;
        while (!done()) {
            if (std::chrono::steady_clock::now() >= end)
                throw std::runtime_error("ARP-NET-TIMEOUT");
            context_.wait_for_completion(20ms);
            context_.dispatch();
        }
    }

private:
    io_context& context_;
    std::thread worker_;
};

http::SessionConfig limits()
{
    http::SessionConfig cfg;
    cfg.read_buffer_size = 1024;
    cfg.parser_limits = {1024, 16, 64, 2048, true};
    return cfg;
}

void lookup(StringView mode)
{
    require(mode == "room" || mode == "missing" || mode == "disconnect" || mode == "truncated",
        "ARP-NET-HTTP-MODE");
    Room room;
    unsigned slot = 0;
    require(!room.apply(slot, message(joinRoute, {1})), "ARP-NET-JOIN");
    io_context context;
    http::ServerConfig config;
    config.session = limits();
    config.max_connections = 1;
    config.max_pending_requests = 1;
    http::Server server(&context, config);
    require(server.route(http::Method::Get, "/v1/rooms/:id") == http::DiagnosticCode::none,
        "ARP-NET-HTTP-ROUTE");
    require(server.start(endpoint::localhost<ipv4>(0)).success(), "ARP-NET-HTTP-LISTEN");
    http::Client client(&context);
    core::pmr::String url{&core::defaultCpuMemoryResource()};
    url += "http://";
    url += server.local_endpoint().to_string();
    url += mode == "missing" ? "/v1/rooms/2" : "/v1/rooms/1";
    const auto request = http::ClientRequest::get(url);
    require(request.success(), "ARP-NET-HTTP-URL");

    bool answered = false, completed = false;
    const char* failure = nullptr;
    byte_buffer snapshot;
    Dispatcher loop(context);
    server.async_next_request(
        [&](const http::SessionStatus& status, http::IncomingRequestPtr incoming) {
            require(status.success() && incoming && incoming->active(), "ARP-NET-HTTP-REQUEST");
            if (mode == "disconnect") {
                incoming->abandon();
                answered = true;
                return;
            }
            http::Response reply;
            if (incoming->param("id") != "1") {
                reply.set_status(http::StatusCode(404));
                reply.set_reason("Not Found");
                reply.set_body_text("unknown room");
            } else {
                reply.set_reason("OK");
                require(reply.add_header("Content-Type", binaryType) == http::DiagnosticCode::none,
                    "ARP-NET-HTTP-HEADER");
                auto bytes = room.snapshot();
                if (mode == "truncated")
                    bytes.pop_back();
                reply.set_body(std::move(bytes));
            }
            incoming->async_respond(reply, [&](const http::SessionStatus& sent) {
                require(sent.success(), "ARP-NET-HTTP-WRITE");
                answered = true;
            });
        });
    client.async_send(request, [&](const http::ClientStatus& status, const http::Response& reply) {
        // A completed HTTP exchange can still reject the requested room.
        if (!status.success())
            failure = "ARP-NET-HTTP-TRANSPORT";
        else if (reply.status().value() == 404)
            failure = "ARP-NET-HTTP-NOT-FOUND";
        else if (reply.status().value() != 200 || reply.header("content-type") != binaryType)
            failure = "ARP-NET-HTTP-RESPONSE";
        else
            snapshot = reply.body();
        completed = true;
    });
    loop.until([&] {
        return answered && completed;
    });
    server.stop();
    loop.until([&] {
        return server.stopped();
    });
    if (failure)
        throw std::runtime_error(failure);
    Room received;
    received.update(snapshot);
    received.report();
}

class Peer final {
public:
    Peer(io_context& context, Room& state) : socket(&context), room_(state) {}

    Socket socket;
    bool closed = false;

    void receive()
    {
        session_.async_read_request(
            socket, [this](const http::SessionStatus& status, const http::Request& request) {
                if (!status.success()) {
                    std::fprintf(stderr,
                        "%s slot=%u\n",
                        status.transport_error
                                || status.diagnostic == http::DiagnosticCode::connection_closed
                            ? "ARP-NET-DISCONNECTED"
                            : "ARP-NET-PARSE",
                        slot_);
                    close();
                    return;
                }
                const char* error = room_.apply(slot_, request);
                http::Response response;
                if (error) {
                    response.set_status(http::StatusCode(409));
                    response.set_reason("Conflict");
                    response.set_content_type(http::ContentType::Plain);
                    response.set_body_text(error);
                } else {
                    response.set_reason("OK");
                    response.add_header("Content-Type", binaryType);
                    response.set_body(room_.snapshot());
                }
                const bool end = !slot_;
                if (end)
                    response.add_header("Connection", "close");
                session_.async_write_response(
                    socket, response, [this, end](const http::SessionStatus& sent) {
                        if (!sent.success())
                            std::fprintf(stderr, "ARP-NET-WRITE slot=%u\n", slot_);
                        if (!sent.success() || end)
                            close();
                        else
                            receive();
                    });
            });
    }

private:
    void close()
    {
        room_.disconnect(slot_);
        socket.async_close([this](const error_code& ec) {
            require(!ec, "ARP-NET-CLOSE");
            closed = true;
        });
    }

    Room& room_;
    http::Session session_{limits()};
    unsigned slot_ = 0;
};

void host(unsigned count)
{
    io_context context;
    Socket listener(&context);
    error_code ec;
    require(listener.open(ec) == 0 && listener.bind(ec, endpoint::localhost<ipv4>(0)) == 0
            && listener.listen(ec, maxSessions) == 0,
        "ARP-NET-LISTEN");
    Room state;
    core::pmr::Vector<core::UniquePtr<Peer>> peers;
    peers.reserve(count);
    Dispatcher loop(context);
    std::printf("{\"port\":%u}\n", static_cast<unsigned>(listener.local_endpoint().port()));
    std::fflush(stdout);
    const auto start = [&](auto& accept) -> void {
        auto& peer = *peers.emplace_back(core::makeUnique<Peer>(context, state));
        listener.async_accept(peer.socket, [&](const error_code& result) {
            require(!result, "ARP-NET-ACCEPT");
            peer.receive();
            if (peers.size() < count)
                accept(accept);
        });
    };
    start(start);
    loop.until(
        [&] {
            if (peers.size() != count)
                return false;
            for (const auto& peer : peers)
                if (!peer->closed)
                    return false;
            return true;
        },
        120s);
    state.report();
}

void join(unsigned port, unsigned slot)
{
    io_context context;
    Socket socket(&context);
    http::Session session(limits());
    Room state;
    Dispatcher loop(context);
    error_code ec;
    require(socket.open(ec) == 0, "ARP-NET-OPEN");
    bool connected = false;
    socket.async_connect(
        endpoint::localhost<ipv4>(static_cast<uint16>(port)), [&](const error_code& result) {
            require(!result, "ARP-NET-CONNECT");
            connected = true;
        });
    loop.until([&] {
        return connected;
    });
    const auto exchange = [&](const http::Request& request) {
        bool done = false;
        session.async_write_request(socket, request, [&](const http::SessionStatus& sent) {
            require(sent.success(), "ARP-NET-SEND");
            session.async_read_response(
                socket, [&](const http::SessionStatus& status, const http::Response& response) {
                    require(status.success(), "ARP-NET-DISCONNECTED");
                    if (response.status().value() == 409) {
                        const auto error = response.body_text();
                        if (error == "ARP-NET-SEQUENCE") {
                            std::puts("{\"rejected\":\"ARP-NET-SEQUENCE\"}");
                            std::fflush(stdout);
                            done = true;
                            return;
                        }
                        if (error == "ARP-NET-OCCUPIED")
                            throw std::runtime_error("ARP-NET-OCCUPIED");
                        if (error == "ARP-NET-BOUNDARY")
                            throw std::runtime_error("ARP-NET-BOUNDARY");
                        throw std::runtime_error("ARP-NET-REJECTED");
                    }
                    require(response.status().value() == 200
                            && response.header("content-type") == binaryType,
                        "ARP-NET-RESPONSE");
                    state.update(response.body());
                    require(
                        bool(state.online & (1u << (slot - 1))) == (request.target() != leaveRoute),
                        "ARP-NET-SLOT");
                    state.report();
                    done = true;
                });
        });
        loop.until([&] {
            return done;
        });
    };
    exchange(message(joinRoute, {static_cast<std::uint8_t>(slot)}));
    char line[32];
    while (std::fgets(line, sizeof(line), stdin)) {
        StringView command(line);
        command = command.substr(0, command.find_first_of("\r\n"));
        if (command == "leave") {
            exchange(message(leaveRoute));
            break;
        }
        if (command == "state")
            exchange(message(stateRoute));
        else if (command == "left" || command == "right" || command == "repeat") {
            const auto seq = state.sequence[slot - 1];
            exchange(movement(command == "repeat" ? seq : seq + 1, command == "left" ? 1 : 2));
        } else
            throw std::runtime_error("ARP-NET-COMMAND");
    }
    bool closed = false;
    socket.async_close([&](const error_code& result) {
        require(!result, "ARP-NET-CLOSE");
        closed = true;
    });
    loop.until([&] {
        return closed;
    });
}

void check()
{
    Room state;
    unsigned player = 0, other = 0;
    const auto* beforeJoin = state.apply(player, message(stateRoute));
    require(beforeJoin && StringView(beforeJoin) == "ARP-NET-NOT-JOINED", "ARP-NET-CHECK");
    require(!state.apply(player, message(joinRoute, {1})), "ARP-NET-CHECK");
    const auto joined = state.snapshot();
    require(!state.apply(player, movement(1, 2)), "ARP-NET-CHECK");
    const auto original = state.snapshot();
    const auto reject = [&](const http::Request& request, StringView code) {
        const auto* error = state.apply(player, request);
        require(error && error == code && state.snapshot() == original, "ARP-NET-CHECK");
    };
    reject(movement(1, 2), "ARP-NET-SEQUENCE");
    reject(movement(3, 1), "ARP-NET-SEQUENCE");
    reject(movement(2, 3), "ARP-NET-DIRECTION");
    reject(message(moveRoute, {2, 0, 0}), "ARP-NET-SIZE");
    reject(message("/v2/move"), "ARP-NET-ROUTE");
    require(state.apply(other, message(joinRoute, {1})) && !other && state.snapshot() == original,
        "ARP-NET-CHECK");
    Room copy;
    copy.update(original);
    require(copy.snapshot() == original && copy.x[0] == 26, "ARP-NET-CHECK");
    const auto rejectSnapshot = [&](const byte_buffer& bytes, StringView expected) {
        try {
            copy.update(bytes);
        } catch (const std::runtime_error& e) {
            require(
                StringView(e.what()) == expected && copy.snapshot() == original, "ARP-NET-CHECK");
            return;
        }
        throw std::runtime_error("ARP-NET-CHECK");
    };
    rejectSnapshot(joined, "ARP-NET-REVISION");
    auto invalid = original;
    invalid[0] = 2;
    rejectSnapshot(invalid, "ARP-NET-VERSION");
    invalid.pop_back();
    rejectSnapshot(invalid, "ARP-NET-SIZE");
    Room conflict = state;
    conflict.x[1]++;
    rejectSnapshot(conflict.snapshot(), "ARP-NET-DISPLACEMENT");
    conflict = state;
    conflict.online = 0;
    rejectSnapshot(conflict.snapshot(), "ARP-NET-REVISION");
    conflict = state;
    conflict.sequence[0] = 0;
    rejectSnapshot(conflict.snapshot(), "ARP-NET-SNAPSHOT");
    std::puts("ARP-NET-CONTRACT room/v1");
}
} // namespace

int main(int argc, char** argv)
try {
    if (argc == 2 && StringView(argv[1]) == "--check") {
        check();
        return 0;
    }
    SocketRuntime runtime;
    require(runtime.valid(), "ARP-NET-RUNTIME");
    if (argc == 3 && StringView(argv[1]) == "--http")
        lookup(argv[2]);
    else if (argc == 3 && StringView(argv[1]) == "--host")
        host(number(argv[2], maxSessions));
    else if (argc == 4 && StringView(argv[1]) == "--join")
        join(number(argv[2], 65535), number(argv[3], 2));
    else
        throw std::runtime_error("ARP-NET-ARGUMENT");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
