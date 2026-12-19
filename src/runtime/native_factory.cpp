#include "option_arb/runtime/session.hpp"
namespace option_arb::runtime {
std::unique_ptr<Session> make_native_session(const SessionRequest &request) {
    return request.connection.provider == Provider::Ctp ? make_ctp_session(request) : make_yd_session(request);
}
} // namespace option_arb::runtime
