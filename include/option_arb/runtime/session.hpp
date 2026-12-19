#pragma once
#include "option_arb/runtime/config.hpp"
#include "option_arb/application/channels.hpp"
#include <memory>
namespace option_arb::runtime {
// 每个Session绑定角色。行情角色没有发单路由；同一易达连接可同时承担两种角色。
struct SessionRequest {
    ConnectionConfig connection;
    std::vector<InstrumentConfig> instruments;
    std::filesystem::path flow_directory;
    bool market{};
    bool execution{};
    std::uint32_t account{1};
};
class EventSink {
  public:
    virtual ~EventSink() = default;
    virtual void on_book(const Book &book) = 0;
    virtual void on_execution(const ExecutionEvent &event) = 0;
};
class Session {
  public:
    virtual ~Session() = default;
    virtual void start() = 0;
    virtual void poll(EventSink &sink) = 0;
    virtual bool initialized() const = 0;
    virtual std::uint32_t trading_day() const = 0;
    virtual ExecutionChannel *execution() = 0;
    virtual void stop() = 0;
};
using SessionFactory = std::unique_ptr<Session> (*)(const SessionRequest &);
std::unique_ptr<Session> make_ctp_session(const SessionRequest &request);
std::unique_ptr<Session> make_yd_session(const SessionRequest &request);
std::unique_ptr<Session> make_native_session(const SessionRequest &request);
MonoNs now_ns();
} // namespace option_arb::runtime
