#pragma once
#include "option_arb/backtest/session.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

namespace option_arb {
// 仅交互历史市场使用；同步文件输出与墙上等待绝不接入实盘热路径。
// Port提供模拟柜台的独立成交/资金，不能从GUI反写账本或伪造归零证明。
template <class Port> class HistoricalTerminal final {
    using Clock = std::chrono::steady_clock;

  public:
    HistoricalTerminal(const HistoricalRunConfig &config, Port &port) : config_(config), port_(port) {
        if (!config_.terminal_enabled)
            return;
        directory_ = config.output / "terminal";
        std::filesystem::create_directories(directory_ / "commands");
        stream_.open(directory_ / "events.jsonl", std::ios::binary);
        if (!stream_)
            throw std::runtime_error("无法创建终端事件日志");
        epoch_ = std::to_string(wall_ms());
        paused_ = config.start_paused;
        speed_ = config.replay_speed;
        emit("hello", "\"epoch\":\"" + epoch_ + "\",\"schema\":1,\"environment\":\"historical\"");
        const auto symbols = config.universe.symbols();
        for (std::size_t i = 0; i < symbols.size(); ++i) {
            // 历史合约标识必须是单个安全标识，拒绝将任意配置拼入JSON。
            if (symbols[i].find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") !=
                std::string::npos)
                throw std::runtime_error("历史合约名称不符合终端协议");
            const auto id = config.universe.instrument_id(i);
            emit("contract", "\"instrument\":" + std::to_string(id) + ",\"symbol\":\"" + symbols[i] +
                                 "\",\"multiplier\":" + std::to_string(id == 1 ? 200 : 100));
        }
    }
    bool enabled() const { return config_.terminal_enabled; }
    bool paused() const { return paused_; }
    bool stop_requested() const { return stop_requested_; }
    // 仅历史回放轮询独立运行目录；停止不产生撤单、成交或强平。
    bool check_stop() {
        if (!enabled())
            return false;
        const auto now = Clock::now();
        if (!stop_requested_ && now - stop_checked_ >= std::chrono::milliseconds(10)) {
            stop_requested_ = std::filesystem::exists(directory_ / "stop.request");
            stop_checked_ = now;
        }
        return stop_requested_;
    }
    // 序号覆盖所有事件，重连可检查缺口；离线日志写失败必须中止，不静默丢事件。
    void emit(const std::string &type, const std::string &fields) {
        if (!enabled())
            return;
        stream_ << "{\"seq\":" << ++sequence_ << ",\"type\":\"" << type << "\"," << fields << "}\n";
        stream_.flush();
        if (!stream_)
            throw std::runtime_error("终端事件写入失败，停止离线运行");
    }
    std::string time_fields() const {
        return "\"day\":" + std::to_string(port_.time.trading_day) + ",\"mono_ns\":\"" +
               std::to_string(port_.time.mono_ns) + "\",\"session\":\"" + std::to_string(port_.session) + "\"";
    }
    // 使用市场的真实模拟成交身份和数量，不能按委托状态推定成交。
    void fill(const TradeFill &fill) {
        if (!enabled())
            return;
        std::ostringstream out;
        out << time_fields() << ",\"reference\":\"" << fill.order.reference << "\",\"trade_id\":\""
            << fill.key.reference << "\",\"instrument\":" << fill.instrument
            << ",\"side\":" << (fill.side == Side::Buy ? 0 : 1)
            << ",\"offset\":" << static_cast<unsigned>(fill.open_close) << ",\"quantity\":" << fill.quantity
            << ",\"price\":" << fill.price / 10.0;
        emit("trade", out.str());
    }
    // 资金来自独立模拟账户，金额分转元；完整持仓快照用于清除旧仓位。
    void publish(PortfolioEngine *engine, bool force = false, bool finished = false) {
        if (!enabled() || !engine)
            return;
        publish_orders();
        complete_commands(*engine, finished);
        const auto now = Clock::now();
        if (!force && now - published_ < std::chrono::milliseconds(200))
            return;
        published_ = now;
        const auto funds = port_.capital.value(port_.time, port_.orders);
        std::ostringstream out;
        out << std::setprecision(18) << time_fields() << ",\"epoch\":\"" << epoch_ << "\",\"paused\":" << paused_
            << ",\"stop_requested\":" << stop_requested_ << ",\"speed\":" << speed_ << ",\"finished\":" << finished << ",\"gate\":\""
            << name(engine->gate()) << "\",\"active_combos\":" << engine->active_count()
            << ",\"orders\":" << port_.submissions << ",\"fills\":" << port_.trade_sequence
            << ",\"reconciliations\":" << port_.reconciliation_count << ",\"equity\":" << funds.equity / 100
            << ",\"collateral\":" << funds.collateral / 100 << ",\"margin\":" << funds.margin / 100
            << ",\"frozen\":" << funds.frozen / 100
            << ",\"available\":" << (funds.collateral - funds.margin - funds.frozen) / 100
            << ",\"interest\":" << funds.interest / 100 << ",\"fees\":" << port_.fees / 100.0
            << ",\"gross\":" << port_.gross / 100.0 << ",\"stress_available\":" << funds.stress_available / 100
            << ",\"valuation_stale\":" << funds.stale << ",\"positions\":[";
        bool comma = false;
        for (const auto &[id, position] : port_.costs) {
            if (comma)
                out << ',';
            comma = true;
            const auto average =
                position.quantity ? position.cost_cents / (100.0 * std::abs(position.quantity) * (id == 1 ? 200 : 100))
                                  : 0;
            out << "{\"instrument\":" << id << ",\"quantity\":" << position.quantity << ",\"price\":" << average << '}';
        }
        out << ']';
        emit("snapshot", out.str());
    }
    // 等待墙上回放节奏时仍消费控制；生产策略不会调用此函数。
    void before(PortfolioEngine *engine, MonoNs next) {
        if (check_stop() || !enabled() || !engine)
            return;
        const auto delta = last_virtual_ && next > last_virtual_ ? next - last_virtual_ : 0;
        // 回放速度只控制墙钟等待；休市长间隔跳过，撮合仍按原始虚拟时间执行。
        const auto seconds = speed_ && delta <= 60'000'000'000ULL ? delta / (1e9 * speed_) : 0.;
        if (pacing_deadline_ == Clock::time_point{})
            pacing_deadline_ = Clock::now();
        pacing_deadline_ += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
        do {
            if (check_stop())
                return;
            const auto wall = Clock::now();
            if (wall - commands_checked_ >= std::chrono::milliseconds(10)) {
                read_commands(*engine);
                commands_checked_ = wall;
            }
            publish(engine);
            if (Clock::now() >= pacing_deadline_)
                break;
            std::this_thread::sleep_until(std::min(pacing_deadline_, Clock::now() + std::chrono::milliseconds(5)));
        } while (true);
        last_virtual_ = next;
    }

  private:
    static long long wall_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
    void reply(std::uint64_t id, const char *status, const char *message) {
        emit("reply",
             "\"id\":\"" + std::to_string(id) + "\",\"status\":\"" + status + "\",\"message\":\"" + message + "\"");
    }
    // 委托按会话及引用去重，只输出变化；委托终态与独立成交仍是两类事件。
    void publish_orders() {
        for (const auto &resting : port_.orders) {
            const auto &order = resting.order;
            const std::string key = std::to_string(port_.session) + "." + std::to_string(order.request.key.reference);
            const auto state = !resting.active             ? (resting.filled == order.request.quantity ? 3 : 4)
                               : resting.filled            ? 2
                               : resting.arrival_processed ? 1
                                                           : 0;
            const auto signature = std::pair{state, resting.filled};
            if (order_states_.contains(key) && order_states_.at(key) == signature)
                continue;
            order_states_[key] = signature;
            std::ostringstream out;
            out << time_fields() << ",\"reference\":\"" << order.request.key.reference
                << "\",\"instrument\":" << order.instrument << ",\"side\":" << (order.side == Side::Buy ? 0 : 1)
                << ",\"offset\":" << static_cast<unsigned>(order.open_close)
                << ",\"quantity\":" << order.request.quantity << ",\"filled\":" << resting.filled
                << ",\"price\":" << order.request.limit_price / 10.0 << ",\"state\":" << state;
            emit("order", out.str());
        }
    }
    // 撤单目标终态不等于空仓；平仓完成还需独立持仓、在途和账本核对。
    void complete_commands(PortfolioEngine &engine, bool finished) {
        if (!pending_)
            return;
        bool done = false;
        if (pending_action_ == 3) {
            done = true;
            for (const auto &order : port_.orders)
                if (order.active && targets_.contains(order.order.request.key.reference))
                    done = false;
        } else {
            done = engine.active_count() == 0 && engine.gate() == Gate::Trading && port_.verifications.empty();
            for (const auto &order : port_.orders)
                done &= !order.active;
            for (const auto &[id, position] : port_.costs) {
                (void)id;
                done &= position.quantity == 0;
            }
        }
        if (done) {
            port_.audit(engine, pending_action_ == 3 ? "manual_cancel" : "manual_exit");
            reply(pending_, "completed",
                  pending_action_ == 3 ? "目标订单已终态；不代表无持仓" : "持仓及在途已独立核对归零");
            pending_ = 0;
        } else if (finished || engine.gate() != Gate::Trading) {
            reply(pending_, "failed", "行情结束或核心门禁异常，撤平未完成");
            pending_ = 0;
        }
    }
    void read_commands(PortfolioEngine &engine) {
        // 命令由管理服务原子改名发布；至多4096个身份，满容量显式失败，不淘汰后重放。
        std::vector<std::filesystem::path> files;
        for (const auto &entry : std::filesystem::directory_iterator(directory_ / "commands")) {
            if (entry.path().extension() == ".cmd" && !seen_.contains(entry.path().filename().string())) {
                files.push_back(entry.path());
            }
        }
        // 按管理服务的序号消费，不能依赖文件系统枚举顺序来决定暂停/恢复次序。
        std::sort(files.begin(), files.end(), [](const auto &left, const auto &right) {
            return std::stoull(left.stem().string()) < std::stoull(right.stem().string());
        });
        for (const auto &file : files) {
            if (seen_.size() >= 4096)
                throw std::runtime_error("终端命令身份容量耗尽");
            seen_.insert(file.filename().string());
            std::ifstream input(file);
            std::uint64_t id{}, session{};
            std::string epoch;
            unsigned action{};
            long long expires{};
            if (!(input >> id >> epoch >> session >> action >> expires))
                throw std::runtime_error("终端命令格式损坏");
            if (epoch != epoch_ || (action != 7 && session != port_.session) || expires < wall_ms()) {
                reply(id, "rejected", "命令过期或会话已变化");
                continue;
            }
            double speed{};
            if (action == 7 && (!(input >> speed) || !std::isfinite(speed) || speed < 0 || speed > 100000)) {
                reply(id, "rejected", "回放速度无效");
                continue;
            }
            execute_command(engine, id, action, speed);
        }
    }
    // 已校验身份的人工意图由策略线程串行执行，撤平仅记录受理，完成另行核对。
    void execute_command(PortfolioEngine &engine, std::uint64_t id, unsigned action, double speed) {
        if (action == 1 || action == 2) {
            if (action == 2 && (pending_ || engine.gate() != Gate::Trading)) {
                reply(id, "rejected", "撤平执行中或核心未就绪，不能继续策略");
                return;
            }
            paused_ = action == 1;
            engine.set_observing(paused_);
            engine.pause_openings(false);
            reply(id, "completed", paused_ ? "策略已暂停：观察模式；行情与回报继续，自动报撤单停止" : "策略已继续：按当前持仓和行情执行");
        } else if (action == 7) {
            speed_ = speed;
            pacing_deadline_ = Clock::now();
            reply(id, "completed", "回放速度已更新；下单延迟和撮合模型不变");
        } else if (action == 3 || action == 4) {
            if (pending_ || engine.gate() != Gate::Trading) {
                reply(id, "rejected", "已有撤平命令或核心门禁异常");
                return;
            }
            paused_ = true;
            engine.set_observing(true);
            engine.pause_openings(true);
            pending_ = id;
            pending_action_ = action;
            targets_.clear();
            for (const auto &order : port_.orders)
                if (order.active)
                    targets_.insert(order.order.request.key.reference);
            reply(id, "executing", "核心已受理，等待市场回报与独立核对");
            if (action == 3)
                engine.cancel_active_orders(port_.time);
            else
                engine.request_manual_exit(port_.time);
            port_.verify_pending(engine);

        } else
            reply(id, "rejected", "未知命令");
        publish(&engine, true);
    }
    const HistoricalRunConfig &config_;
    Port &port_;
    std::filesystem::path directory_;
    std::ofstream stream_;
    std::string epoch_;
    std::uint64_t sequence_{}, pending_{};
    unsigned pending_action_{};
    bool paused_{};
    bool stop_requested_{};
    Clock::time_point stop_checked_{};
    double speed_{};
    MonoNs last_virtual_{};
    Clock::time_point published_{}, commands_checked_{}, pacing_deadline_{};
    std::unordered_set<std::string> seen_;
    std::set<std::uint64_t> targets_;
    std::map<std::string, std::pair<int, Quantity>> order_states_;
};
} // namespace option_arb
