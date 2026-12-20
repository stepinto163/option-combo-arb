#include "option_arb/backtest/probability_matcher.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace option_arb {
namespace {
// SplitMix64 固定散列：相同数据、参数与种子必须复现同一串抽样值，禁止改用随机设备。
std::uint64_t mix(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}
// 保留固定散列与53位映射，保证相同数据、参数和种子的历史结果可复现。
// 取 53 位有效位映射到 [0,1)，与固定种子共同保证历史结果逐字节可复现。
double uniform(std::uint64_t value) {
    return static_cast<double>(mix(value) >> 11) / 9007199254740992.0;
}

// 中金所连续竞价时段判定：跨午休或非连续竞价的前后盘口不能用于插值。
bool same_session(MonoNs left, MonoNs right) {
    constexpr MonoNs second = 1'000'000'000;
    const auto previous_second = left / second % 86400;
    const auto next_second = right / second % 86400;
    return (previous_second >= 34200 && next_second < 41400) ||
           (previous_second >= 46800 && next_second < 53820);
}

// 前后盘口必须包围本次尝试时间；跨日、午休或非连续竞价不能插值。
bool brackets_arrival(const Book& previous, const Book* next, MonoNs now) {
    return next && next->instrument == previous.instrument && next->trading_day == previous.trading_day &&
           next->continuous && next->bid_count != 0 && next->ask_count != 0 &&
           // now 必须严格落在前后两张盘口之间，否则只能用前盘口，不能向外推断。
           next->received_ns > previous.received_ns && now < next->received_ns &&
           same_session(previous.received_ns, next->received_ns);
}

// 后盘口只用于估算旧价位流动性的留存；它不是策略可见行情，也不是成交价来源。
void calculate_survival(const Book& previous, const Book& next, Side side, MonoNs now,
                        const ProbabilityPolicy& policy, ProbabilityEvidence& evidence,
                        std::size_t level, Quantity preceding_quantity) {
    const bool buy = side == Side::Buy;
    const auto& top = buy ? previous.asks[level] : previous.bids[level];
    const auto& levels = buy ? next.asks : next.bids;
    // depth_limit 截断后盘口可见档数，与策略信号使用同一深度，防止回测偷看更深档位。
    const auto count = std::min(policy.depth_limit, buy ? next.ask_count : next.bid_count);
    // retained 汇总价格不差于目标档的后盘口量，是「挂单活到订单到达时刻」的容量代理。
    Quantity retained = 0;
    for (std::size_t index = 0; index < count; ++index) {
        if (buy ? levels[index].price <= top.price : levels[index].price >= top.price) {
            retained += levels[index].quantity;
        }
    }
    // elapsed_fraction 是到达时刻在两张快照间隔中的位置；盘口约 500ms 一张，订单假设 10ms 到达。
    const auto gap = next.received_ns - previous.received_ns;
    evidence.elapsed_fraction = static_cast<double>(now - previous.received_ns) / gap;
    // 累计可接受价格范围扣除前面档位的原数量，避免将容量重复归属给各档。
    const auto retained_at_level = std::max<Quantity>(0, retained - preceding_quantity);
    // retention 即 s = min(1, V+/V-)，属容量分摊假设，不是可观测的真实队列身份。
    evidence.retention = std::min(1.0, static_cast<double>(retained_at_level) / top.quantity);
    // adverse 用后盘口最优价相对目标档的不利变动除以价差，衡量价格跑离程度。
    const auto adverse_move = buy ? levels[0].price - top.price : top.price - levels[0].price;
    const auto spread = std::max<PriceUnits>(2, previous.asks[0].price - previous.bids[0].price);
    evidence.adverse = static_cast<double>(std::max<PriceUnits>(0, adverse_move)) / spread;
    // unit_probability 是单手成交概率；s=1 时直接给 1，文档已标注该情形可能偏乐观。
    evidence.unit_probability = liquidity_survival(evidence.elapsed_fraction, evidence.retention,
                                                   evidence.adverse, policy.loss_weight);
}
}

// p = s + (1-s)(1-r)exp[-w*r*(a+1-s)]：r=0 必成交，r 趋近 1 时收敛到 s。
double liquidity_survival(double elapsed, double retention, double adverse, double weight) {
    // 四个参数必须有限且有界，越界直接拒绝而不是截断，避免悄悄改变回测口径。
    if (!std::isfinite(elapsed) || !std::isfinite(retention) || !std::isfinite(adverse) || !std::isfinite(weight) ||
        elapsed < 0 || elapsed > 1 || retention < 0 || retention > 1 || adverse < 0 || weight < 0) {
        throw std::invalid_argument("概率模型参数越界");
    }
    return retention + (1 - retention) * (1 - elapsed) * std::exp(-weight * elapsed * (adverse + 1 - retention));
}

// base 不含合约与方向：同一张前盘口、同一手数序号的三腿共享同一部分随机数。
double liquidity_draw(const ProbabilityPolicy& policy, const Book& previous, Side side, Quantity slot) {
    const auto base = policy.seed ^ previous.received_ns ^ mix(static_cast<std::uint64_t>(slot));
    // local 混入 instrument*2+side，使每腿仍保留独立部分。
    const auto local = base ^ mix(static_cast<std::uint64_t>(previous.instrument) * 2 + (side == Side::Buy ? 0 : 1));
    // 相同时间标签/手数序号共享部分随机因素；该比例不是三腿成交相关系数。
    // shared_fraction 是混合比例而非真实成交相关系数；时间标签不一致的腿不共享该因子。
    return uniform(local ^ 0xa0761d6478bd642fULL) < policy.shared_fraction ? uniform(base) : uniform(local ^ 0xe7037ed1a0b428dbULL);
}

// 校验 loss_weight 在 [0,100]、shared_fraction 在 [0,1]、max_gap_ns 不超过 5 秒、depth_limit 不超过盘口深度。
ProbabilityMatcher::ProbabilityMatcher(ProbabilityPolicy policy) : policy_(policy) {
    if (!std::isfinite(policy.loss_weight) || policy.loss_weight < 0 || policy.loss_weight > 100 ||
        !std::isfinite(policy.shared_fraction) || policy.shared_fraction < 0 || policy.shared_fraction > 1 ||
        policy.max_gap_ns == 0 || policy.max_gap_ns > 5'000'000'000ULL ||
        policy.depth_limit == 0 || policy.depth_limit > book_depth) {
        throw std::invalid_argument("概率撮合权重、共同因素或跨度参数无效");
    }
}

// 一次到达事件只做一次撮合尝试，返回逐档证据供报告复算与归因。
std::vector<ProbabilityEvidence> ProbabilityMatcher::attempt(const Book& previous, const Book* next,
                                                            RestingReplayOrder& resting, MonoNs now) {
    ProbabilityEvidence evidence;
    const auto& order = resting.order;
    // 先确认订单到达且撤单尚未生效；此次重构保留同刻撤单优先的约定。
    if (!resting.active || previous.instrument != order.instrument || now < resting.eligible_at ||
        (resting.cancel_at && resting.cancel_at <= now)) {
        evidence.status = "inactive";
        return {evidence};
    }
    resting.arrival_processed = true;
    // 失败也算一次尝试，不能在同一盘口反复抽样直到成交。
    if (resting.last_attempt_book_ns == previous.received_ns) {
        evidence.status = "already_attempted";
        return {evidence};
    }
    resting.last_attempt_book_ns = previous.received_ns;
    // 前盘口必须是连续竞价且双边有量；集合竞价或单边盘口不参与概率撮合。
    if (!previous.continuous || previous.bid_count == 0 || previous.ask_count == 0 || previous.received_ns > now) {
        evidence.status = "invalid_previous";
        return {evidence};
    }
    const bool buy = order.side == Side::Buy;
    const auto& top = buy ? previous.asks[0] : previous.bids[0];
    evidence.price = top.price;
    // 限价不可对盘（买价低于卖一、卖价高于买一）时直接记为不可成交，不消耗档位预算。
    if (buy ? top.price > order.request.limit_price : top.price < order.request.limit_price) {
        evidence.status = "limit_not_marketable";
        return {evidence};
    }
    if (!brackets_arrival(previous, next, now)) {
        evidence.status = "missing_bracket";
        return {evidence};
    }
    // gap 超过 max_gap_ns 视为缺失区间，禁止跨长时间空档插值。
    const auto gap = next->received_ns - previous.received_ns;
    if (gap > policy_.max_gap_ns) {
        evidence.status = "gap_too_long";
        return {evidence};
    }
    return sweep_visible_levels(previous, *next, resting, now);
}

// 同一次到达事件即可扫多档；无需等待下一张500ms快照，不把均价伪造成成交价。
std::vector<ProbabilityEvidence> ProbabilityMatcher::sweep_visible_levels(
    const Book& previous, const Book& next, RestingReplayOrder& resting, MonoNs now) {
    const bool buy = resting.order.side == Side::Buy;
    const auto& levels = buy ? previous.asks : previous.bids;
    const auto count = std::min(policy_.depth_limit, buy ? previous.ask_count : previous.bid_count);
    std::vector<ProbabilityEvidence> result;
    // slot_offset 累计前档原数量，使后档的留存与抽样不重复占用同一份可见容量。
    Quantity slot_offset = 0;
    for (std::size_t level = 0; level < count && resting.active; ++level) {
        const auto price = levels[level].price;
        const auto limit = resting.order.request.limit_price;
        // 超出限价的档位立即停止扫档，不把不可成交档位计入均价或证据。
        if (buy ? price > limit : price < limit) {
            break;
        }
        ProbabilityEvidence evidence;
        evidence.level = level + 1;
        evidence.price = price;
        // 逐档计算留存与抽样；同一次到达即可扫多档，无需等待下一张 500ms 快照。
        calculate_survival(previous, next, resting.order.side, now, policy_, evidence, level, slot_offset);
        sample_available_quantity(previous, resting, evidence, level, slot_offset);
        result.push_back(std::move(evidence));
        slot_offset += levels[level].quantity;
    }
    return result;
}

// 档位预算按快照共享；失败也消耗容量，重报不能重新抽取同一份流动性。
void ProbabilityMatcher::sample_available_quantity(const Book& previous, RestingReplayOrder& resting,
                                                   ProbabilityEvidence& evidence, std::size_t level,
                                                   Quantity slot_offset) {
    const auto& order = resting.order;
    const auto& top = order.side == Side::Buy ? previous.asks[level] : previous.bids[level];
    // 预算按 (合约, 方向, 盘口时间标签) 共享：同一快照上的多个挂单争夺同一份可见量。
    auto& budget = budgets_[{previous.instrument, order.side}];
    if (budget.snapshot != previous.received_ns) {
        budget = {previous.received_ns, {}};
    }
    auto& claimed = budget.claimed[level];
    evidence.slot_start = slot_offset + claimed;
    evidence.available = std::max<Quantity>(0, top.quantity - claimed);
    // allocated 取剩余委托量与本档未被认领量的较小值，不能超发。
    const auto remaining = order.request.quantity - resting.filled;
    evidence.allocated = std::min(remaining, evidence.available);
    // 全量成交概率仅为 unit_probability 的剩余手数次幂；部分量时置 0，表示不承诺整笔成交。
    evidence.full_probability = evidence.allocated == remaining ? std::pow(evidence.unit_probability, remaining) : 0;
    // 成交或推定流失均占用此批可见数量；重报/归档不得重新使用同一份数量。
    for (Quantity index = 0; index < evidence.allocated; ++index) {
        // 逐手抽签，draw 小于单手概率即记为成交；抽签值固定在证据中便于独立复算。
        const auto draw = liquidity_draw(policy_, previous, order.side, slot_offset + claimed++);
        evidence.draws.push_back(draw);
        evidence.filled += draw < evidence.unit_probability;
    }
    resting.filled += evidence.filled;
    resting.active = resting.filled != order.request.quantity;
    evidence.status = "sampled";
}
}
