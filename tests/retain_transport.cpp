#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <cx7000/ads.hpp>
#include <functional>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
namespace
{
using Bytes = std::vector<std::uint8_t>;
constexpr unsigned tag = 0x12345678;
void check(bool ok, const std::string &why)
{
    if (!ok)
        throw std::runtime_error(why);
}
unsigned get(std::span<const std::uint8_t> b, unsigned at, unsigned n = 4)
{
    check(at + n <= b.size(), "truncated ADS packet");
    unsigned v = 0;
    for (unsigned i = 0; i < n; ++i)
        v |= unsigned(b[at + i]) << (8 * i);
    return v;
}
void put(Bytes &b, unsigned at, unsigned value, unsigned n = 4)
{
    check(at + n <= b.size(), "bad fake packet offset");
    for (unsigned i = 0; i < n; ++i)
        b[at + i] = value >> (8 * i);
}
void append(Bytes &b, unsigned v, unsigned n = 4)
{
    for (unsigned i = 0; i < n; ++i)
        b.push_back(v >> (8 * i));
}
bool receive(int fd, std::uint8_t *p, unsigned bytes)
{
    unsigned done = 0;
    while (done < bytes)
    {
        auto n = ::recv(fd, p + done, bytes - done, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (!n && !done)
            return false;
        check(n > 0, "fake ADS receive failed");
        done += n;
    }
    return true;
}
void send(int fd, const Bytes &b)
{
    unsigned done = 0;
    while (done < b.size())
    {
        auto n = ::send(fd, b.data() + done, b.size() - done, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        check(n > 0, "fake ADS send failed");
        done += n;
    }
}
unsigned crc(const Bytes &b)
{
    unsigned v = 0xffffffff;
    for (auto x : b)
        v = cx7000::process_crc_byte(v, x);
    return v ^ 0xffffffff;
}
struct State
{
    Bytes runtime = Bytes(128), metadata = Bytes(128), snapshot = Bytes(8192);
    unsigned boot_tag = tag, commands{}, raw_reads{}, command_result{}, boot_reads{}, change_at_boot_read{}, remaining_boot_reads{};
    bool torn_once{}, torn_always{}, change_program{}, torn_ack{}, change_after_snapshot{};
    State()
    {
        for (unsigned i = 0; i < snapshot.size(); ++i)
            snapshot[i] = (i * 13 + 17) & 255;
        put(runtime, 0, 0x43584932);
        put(runtime, 4, 2);
        put(runtime, 8, 128);
        put(runtime, 12, tag);
        put(runtime, 16, 1);
        put(runtime, 20, 4);
        put(runtime, 24, 4);
        put(runtime, 28, 28);
        put(runtime, 32, 28);
        put(runtime, 36, 2);
        put(runtime, 100, 16);
        put(metadata, 0, 0x43585232);
        put(metadata, 4, 1);
        put(metadata, 8, 128);
        put(metadata, 12, 2);
        put(metadata, 16, 8192);
        put(metadata, 20, crc(snapshot));
        put(metadata, 24, 0x03010002);
        put(metadata, 32, 320);
        put(metadata, 36, 128);
        put(metadata, 44, 8);
        put(metadata, 48, 1);
        put(metadata, 56, 0xe0000);
        const std::string name = "transport-test/v1";
        std::copy(name.begin(), name.end(), metadata.begin() + 64);
        unsigned owner = 2166136261U;
        for (auto c : name)
            owner = (owner ^ unsigned(c)) * 16777619U;
        put(metadata, 40, owner);
    }
    Bytes read(unsigned offset, unsigned bytes)
    {
        if (offset == 0x5e8ac && bytes == 8)
        {
            ++boot_reads;
            const bool delayed_change=remaining_boot_reads&&!--remaining_boot_reads;
            if (change_at_boot_read == boot_reads || delayed_change)
            {
                boot_tag ^= 1;
                put(runtime, 12, boot_tag);
            }
            Bytes out;
            append(out, boot_tag);
            append(out, 0x43585302);
            return out;
        }
        if (offset >= 0xa0000 && offset + std::uint64_t(bytes) <= 0xa0080)
        {
            if (offset == 0xa0000 && bytes == 128 && commands && torn_ack)
            {
                torn_ack = false;
                auto out = runtime;
                put(out, 36, 3);
                put(out, 80, 0);
                return out;
            }
            return {runtime.begin() + offset - 0xa0000, runtime.begin() + offset - 0xa0000 + bytes};
        }
        if ((offset == 0xc0000 || offset == 0xd0000) && bytes == 4)
            return Bytes(4);
        if (offset == 0xe2000 && bytes == 128)
            return metadata;
        if (offset >= 0xe0000 && offset + std::uint64_t(bytes) <= 0xe2000)
        {
            ++raw_reads;
            auto out = Bytes(snapshot.begin() + offset - 0xe0000, snapshot.begin() + offset - 0xe0000 + bytes);
            if (offset == 0xe1000)
            {
                if(change_after_snapshot){remaining_boot_reads=2;change_after_snapshot=false;}
                if (torn_once || torn_always)
                {
                    put(metadata, 12, get(metadata, 12) + 2);
                    torn_once = false;
                }
                if (change_program)
                {
                    boot_tag ^= 1;
                    change_program = false;
                }
            }
            return out;
        }
        throw std::runtime_error("unexpected ADS read address " + std::to_string(offset));
    }
    void write(unsigned offset, std::span<const std::uint8_t> bytes)
    {
        check(offset == 0xa0080 && bytes.size() == 32, "retain transport wrote outside command mailbox");
        cx7000::ProcessRuntimeCommand c{get(bytes, 0),  cx7000::ProcessCommandKind(get(bytes, 4)),
                                        get(bytes, 8),  get(bytes, 12),
                                        get(bytes, 16), get(bytes, 20),
                                        get(bytes, 24), get(bytes, 28)};
        check(unsigned(c.operation) == 5 && c.index == get(metadata, 28) && c.scalar == get(metadata, 32) &&
                  c.value_low == get(metadata, 40) && c.value_high == get(metadata, 20) && c.boot_tag == boot_tag &&
                  c.checksum == cx7000::process_command_checksum(c),
              "invalid authorize command5 payload/CRC/identity");
        ++commands;
        put(runtime, 76, c.sequence);
        put(runtime, 80, command_result);
        put(metadata, 12, get(metadata, 12) + 2);
        if (command_result)
        {
            put(metadata, 48, 3);
            put(metadata, 44, 14);
            put(runtime, 48, 9);
            put(runtime, 44, 2);
        }
        else
        {
            put(metadata, 48, 2);
            put(metadata, 44, 0);
            put(metadata, 52, 1);
            put(runtime, 44, 1);
        }
    }
};
class Server
{
  public:
    Server()
    {
        listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        check(listener >= 0, "socket failed");
        int reuse = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(48898);
        a.sin_addr.s_addr = htonl(0x7f000005);
        check(!bind(listener, reinterpret_cast<sockaddr *>(&a), sizeof(a)) && !listen(listener, 4),
              "bind fake ADS127.0.0.5 failed");
        worker = std::thread([&] { serve(); });
    }
    ~Server() { stop(); }
    template <class Fn> auto change(Fn fn)
    {
        std::scoped_lock lock(mutex);
        return fn(state);
    }
    void reset()
    {
        change([](State &s) { s = State{}; });
    }
    void finish()
    {
        stop();
        check(error.empty(), error);
    }

  private:
    void stop()
    {
        if (!worker.joinable())
            return;
        stopping = true;
        shutdown(listener, SHUT_RDWR);
        if (client >= 0)
            shutdown(client, SHUT_RDWR);
        worker.join();
        close(listener);
    }
    void serve() noexcept
    {
        try
        {
            while (!stopping)
            {
                int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd < 0 && stopping)
                    return;
                check(fd >= 0, "accept failed");
                client = fd;
                while (!stopping)
                {
                    Bytes tcp(6);
                    if (!receive(fd, tcp.data(), 6))
                        break;
                    auto n = get(tcp, 2);
                    check(n >= 32 && n < 65536, "bad ADS framing");
                    Bytes request(n);
                    check(receive(fd, request.data(), n), "missing ADS body");
                    Bytes payload;
                    {
                        std::scoped_lock lock(mutex);
                        put(state.runtime,36,(get(state.runtime,36)+2)&~1U);
                        put(state.runtime,40,get(state.runtime,40)+1);
                        const auto cmd = get(request, 16, 2);
                        check(get(request, 6, 2) == 851, "wrong target ADSport");
                        append(payload, 0);
                        if (cmd == 4)
                        {
                            append(payload, 5, 2);
                            append(payload, 0, 2);
                        }
                        else if (cmd == 2)
                        {
                            check(get(request, 32) == 0x4040, "wrong ADSgroup");
                            auto out = state.read(get(request, 36), get(request, 40));
                            append(payload, out.size());
                            payload.insert(payload.end(), out.begin(), out.end());
                        }
                        else if (cmd == 9)
                        {
                            check(get(request,32)==0xf080,"unexpected ADS read/write group");
                            const auto count=get(request,36);check(count>=4&&count<=64&&get(request,44)==count*12&&request.size()==48+count*12,"bad SumRead descriptors");
                            Bytes out(count*4);
                            for(unsigned i=0;i<count;++i){
                                const auto at=48+i*12;check(get(request,at)==0x4040,"wrong SumRead field group");
                                const auto bytes=state.read(get(request,at+4),get(request,at+8));
                                check(bytes.size()==get(request,at+8),"wrong SumRead field size");
                                out.insert(out.end(),bytes.begin(),bytes.end());
                            }
                            check(out.size()==get(request,40),"wrong SumRead response size");
                            append(payload,out.size());payload.insert(payload.end(),out.begin(),out.end());
                        }
                        else if (cmd == 3)
                        {
                            check(get(request, 32) == 0x4040 && get(request, 40) == request.size() - 44,
                                  "bad ADSwrite");
                            state.write(get(request, 36), std::span<const std::uint8_t>(request).subspan(44));
                        }
                        else
                            throw std::runtime_error("unexpected ADScommand");
                    }
                    Bytes reply(request.begin(), request.begin() + 32);
                    std::swap_ranges(reply.begin(), reply.begin() + 8, reply.begin() + 8);
                    put(reply, 18, 5, 2);
                    put(reply, 20, payload.size());
                    put(reply, 24, 0);
                    reply.insert(reply.end(), payload.begin(), payload.end());
                    Bytes framed(2);
                    append(framed, reply.size());
                    framed.insert(framed.end(), reply.begin(), reply.end());
                    send(fd, framed);
                }
                close(fd);
                client = -1;
            }
        }
        catch (const std::exception &e)
        {
            if (!stopping)
                error = e.what();
        }
    }
    int listener{};
    std::atomic<int> client{-1};
    std::atomic<bool> stopping{};
    std::thread worker;
    std::mutex mutex;
    State state;
    std::string error;
};
template <class Fn> void reject(Fn fn, std::string_view expected)
{
    try
    {
        fn();
    }
    catch (const std::exception &e)
    {
        check(std::string(e.what()).find(expected) != std::string::npos,
              "unexpected rejection: " + std::string(e.what()));
        return;
    }
    throw std::runtime_error("expected rejection: " + std::string(expected));
}
void tests(Server &server, cx7000::OutputReceiver &receiver)
{
    auto initial = receiver.retain_snapshot();
    check(initial.bytes.size() == 8192 && initial.metadata.payload_bytes == 128 &&
              !std::strcmp(initial.metadata.identity, "transport-test/v1"),
          "coherent retain snapshot not returned");
    auto ready = receiver.authorize_retain(initial);
    check(ready.metadata.state == cx7000::ProcessRetainState::ready &&
              server.change([](State &s) { return s.commands; }) == 1,
          "authorization not confirmed ready");
    server.reset();
    server.change([](State &s) { s.torn_once = true; });
    receiver.retain_snapshot();
    check(server.change([](State &s) { return s.raw_reads; }) == 4, "torn metadata did not retry full snapshot");
    server.reset();
    server.change([](State &s) { s.torn_always = true; });
    reject([&] { receiver.retain_snapshot(); }, "changed during every");
    server.reset();
    server.change([](State &s) { put(s.metadata, 12, 3); });
    reject([&] { receiver.retain_snapshot(); }, "changed during every");
    server.reset();
    server.change([](State &s) { put(s.metadata, 44, 13); put(s.metadata, 48, 3); });
    reject([&] { receiver.retain_snapshot(); }, "native error 13");
    check(server.change([](State &s) { return s.raw_reads; }) == 0, "unavailable native storage was returned as a physical backup");
    server.reset();
    server.change([](State &s) { s.snapshot[42] ^= 1; });
    reject([&] { receiver.retain_snapshot(); }, "CRC mismatch");
    server.reset();
    server.change([](State &s) { put(s.metadata, 40, get(s.metadata, 40) ^ 1); });
    reject([&] { receiver.retain_snapshot(); }, "identity and owner");
    check(server.change([](State &s) { return s.raw_reads; }) == 0, "invalidowner read arbitrarybank");
    server.reset();
    server.change([](State &s) { put(s.metadata, 56, 0xfffffff0); });
    reject([&] { receiver.retain_snapshot(); }, "Invalid native retain");
    server.reset();
    server.change([](State &s) { put(s.metadata, 32, 8256); });
    reject([&] { receiver.retain_snapshot(); }, "Invalid native retain");
    server.reset();
    server.change([](State &s) { put(s.runtime, 100, 0); });
    reject([&] { receiver.retain_snapshot(); }, "no native retain");
    server.reset();
    server.change([](State &s) { s.change_program = true; });
    reject([&] { receiver.retain_snapshot(); }, "program changed");
    server.reset();
    auto stale = receiver.retain_snapshot();
    server.change(
        [](State &s)
        {
            s.snapshot[17] ^= 1;
            put(s.metadata, 20, crc(s.snapshot));
            put(s.metadata, 12, 4);
        });
    reject([&] { receiver.authorize_retain(stale); }, "changed after its backup");
    check(server.change([](State &s) { return s.commands; }) == 0, "stale backup sentauthorise");
    server.reset();
    server.change(
        [](State &s)
        {
            put(s.metadata, 48, 3);
            put(s.metadata, 44, 9);
        });
    reject([&] { receiver.retain_snapshot(); }, "native error 9");
    auto foreign = initial;
    foreign.metadata.state = cx7000::ProcessRetainState::fault;
    foreign.metadata.native_error = 9;
    reject([&] { receiver.authorize_retain(foreign); }, "awaiting physical");
    server.reset();
    auto changed_before_command = receiver.retain_snapshot();
    server.change([](State &s) { s.change_after_snapshot = true; });
    reject([&] { receiver.authorize_retain(changed_before_command); }, "program changed after its retain backup");
    check(server.change([](State &s) { return s.commands; }) == 0,
          "program change between snapshot and command authorized new program");
    server.reset();
    server.change(
        [](State &s)
        {
            put(s.runtime, 48, 9);
            put(s.runtime, 44, 2);
        });
    reject([&] { receiver.set_sketch_running(true); }, "runtime fault 9");
    check(server.change([](State &s) { return s.commands; }) == 0, "faulted program received start command");
    server.reset();
    auto pending = receiver.retain_snapshot();
    server.change(
        [](State &s)
        {
            s.command_result = 8;
            s.torn_ack = true;
        });
    reject([&] { receiver.authorize_retain(pending); }, "rejected program command (8)");
    check(server.change([](State &s) { return s.commands; }) == 1, "rejected/tornack causedduplicatewrites");
}
} // namespace
int main()
{
    try
    {
        Server server;
        {
            cx7000::OutputReceiver receiver({"127.0.0.5", "1.2.3.4.5.6", "Retain wire model"}, "192.0.2.10.1.1",
                                            std::nullopt, true);
            tests(server, receiver);
        }
        server.finish();
        std::cout
            << "ADS retain snapshot coherence, CRC/owner/range guards, backup identity and command5 tests passed.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
