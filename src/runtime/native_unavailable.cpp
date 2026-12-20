#include "option_arb/runtime/session.hpp"
#include <stdexcept>
namespace option_arb::runtime {
std::unique_ptr<Session> make_native_session(const SessionRequest &) {
    throw std::runtime_error("此构建未包含CTP/易达SDK会话；历史市场可运行，真实连接须启用两套SDK构建");
}
} // namespace option_arb::runtime
