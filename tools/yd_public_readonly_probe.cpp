#include "ydApi.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <map>
#include <set>
#include <mutex>

// 只读公共环境探针：不提供任何报单、撤单、调资或权限修改入口。
class ReadOnlyListener final : public YDListener {
public:
    YDApi* api{};
    std::string auth;
    bool cffex{false};
    std::map<int, std::string> subscribed;
    std::mutex subscriptionsMutex;
    std::atomic<bool> futureQuote{false};
    std::atomic<bool> optionQuote{false};
    std::atomic<bool> loginAttempted{false};
    std::atomic<bool> loginOk{false};
    std::atomic<bool> caughtUp{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> destroyed{false};
    std::atomic<int> quotes{0};
    std::atomic<int> orders{0};
    std::atomic<int> trades{0};

    void notifyEvent(int event) override {
        std::cout << "EVENT code=" << event << '\n';
        if (event == YD_AE_TCPTradeDisconnected) failed = true;
    }
    void notifyReadyForLogin(bool previousFailed) override {
        // 限制为一次登录，不反复尝试公共账号，不在断线后自动重新登录。
        if (previousFailed || loginAttempted.exchange(true)) {
            failed = true;
            return;
        }
        bool sent = api->login("001", "001", "yd_dev_1.0", auth.c_str());
        std::cout << "LOGIN_SENT accepted=" << sent << '\n';
        if (!sent) failed = true;
    }
    void notifyLogin(int error, int maxOrderRef, bool monitor) override {
        std::cout << "LOGIN error=" << error << " monitor=" << monitor << '\n';
        loginOk = error == 0;
        if (error) failed = true;
    }
    void notifyFinishInit() override {
        std::cout << "INIT trading_day=" << api->getTradingDay()
                  << " instruments=" << api->getInstrumentCount()
                  << " exchanges=" << api->getExchangeCount() << '\n';
        for (int i = 0; i < api->getExchangeCount(); ++i) {
            const auto* exchange = api->getExchange(i);
            std::cout << "EXCHANGE id=" << exchange->ExchangeID
                      << " connections=" << exchange->ConnectionCount << '\n';
        }
        std::map<std::string, int> counts;
        std::set<std::string> selected;
        int subscriptions = 0;
        for (int i = 0; i < api->getInstrumentCount(); ++i) {
            const auto* instrument = api->getInstrument(i);
            std::string name(instrument->InstrumentID);
            const auto family = name.substr(0, 2);
            const bool indexProduct = family == "IM" || family == "MO" || family == "IF" ||
                                      family == "IO" || family == "IH" || family == "HO";
            if (indexProduct && name.size() > 2) ++counts[family];
            // 中金所每族只取一个合约；旧上期所路径仍最多六个铜期货。
            const bool candidate = cffex ? (indexProduct && name.size() > 2 && !selected.count(family)) :
                (instrument->ProductClass == YD_PC_Futures && family == "cu");
            if (candidate && subscriptions < 6) {
                {
                    std::lock_guard<std::mutex> lock(subscriptionsMutex);
                    subscribed[instrument->InstrumentRef] = name;
                }
                const bool accepted = api->subscribe(instrument);
                std::cout << "SUBSCRIBE instrument=" << name << " accepted=" << accepted << '\n';
                selected.insert(family);
                ++subscriptions;
            }
        }
        std::cout << "TARGET_INSTRUMENTS";
        for (const auto* family : {"IM", "MO", "IF", "IO", "IH", "HO"})
            std::cout << ' ' << family << '=' << counts[family];
        std::cout << '\n';
    }
    void notifyCaughtUp() override {
        const auto* account = api->getMyAccount();
        // 仅记录查询是否成功，不打印公共账户余额或历史交易详情。
        std::cout << "CAUGHT_UP account_present=" << (account != nullptr) << '\n';
        caughtUp = true;
    }
    void notifyMarketData(const YDMarketData* quote) override {
        std::string name;
        {
            std::lock_guard<std::mutex> lock(subscriptionsMutex);
            const auto found = subscribed.find(quote->InstrumentRef);
            if (found == subscribed.end()) return;
            name = found->second;
        }
        // 产品占位记录或零盘口不算行情就绪，必须收到可用双边报价。
        if (quote->BidPrice <= 0 || quote->AskPrice < quote->BidPrice ||
            quote->BidVolume <= 0 || quote->AskVolume <= 0) return;
        if (name.rfind("IM", 0) == 0) futureQuote = true;
        if (name.rfind("MO", 0) == 0) optionQuote = true;
        int count = ++quotes;
        if (count <= 12) {
            std::cout << "QUOTE instrument=" << name << " depth=1 instrument_ref=" << quote->InstrumentRef
                      << " trading_day=" << quote->TradingDay
                      << " timestamp=" << quote->TimeStamp
                      << " bid=" << quote->BidPrice << " bid_qty=" << quote->BidVolume
                      << " ask=" << quote->AskPrice << " ask_qty=" << quote->AskVolume << '\n';
        }
    }
    void notifyOrder(const YDOrder*, const YDInstrument*, const YDAccount*) override { ++orders; }
    void notifyTrade(const YDTrade*, const YDInstrument*, const YDAccount*) override { ++trades; }
    void notifyAfterApiDestroy() override { destroyed = true; }
};

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    ReadOnlyListener listener;
    const std::string environment = argc > 1 ? argv[1] : "SHFE";
    if (environment != "SHFE" && environment != "CFFEX") return 2;
    listener.cffex = environment == "CFFEX";
    const auto port = listener.cffex ? "40600" : "41600";
    std::cout << "ENVIRONMENT exchange=" << environment << " port=" << port << " depth=1\n";
    // 公开测试授权码由手册读取后经标准输入传入，不写入源码、命令行或日志。
    if (!std::getline(std::cin, listener.auth) || listener.auth.empty()) return 2;
    std::cout << "SDK_VERSION " << getYDVersion() << '\n';
    const std::string config =
        std::string("TradingServerIP=118.190.175.212\nTradingServerPort=") + port + "\n" +
        "TradingProtocol=TCP\nTradingServerTimeout=10\nTCPTradingCPUID=-1\n"
        "ConnectTCPMarketData=yes\nTCPMarketDataTimeout=10\nTCPMarketDataCPUID=-1\n"
        "ReceiveUDPMarketData=no\nRecalcMode=off\nTimerCPUID=-1\n";
    listener.api = makeYDApiFromConfig(config.c_str());
    if (!listener.api || !listener.api->start(&listener)) {
        std::cout << "START_FAILED\n";
        return 3;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    while (std::chrono::steady_clock::now() < deadline && !listener.failed) {
        if (listener.caughtUp && listener.quotes >= 3 && (!listener.cffex || (listener.futureQuote && listener.optionQuote))) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool success = listener.loginOk && listener.caughtUp && listener.quotes > 0 && !listener.failed &&
        (!listener.cffex || (listener.futureQuote && listener.optionQuote));
    std::cout << "RESULT login=" << listener.loginOk << " caught_up=" << listener.caughtUp
              << " quotes=" << listener.quotes << " historical_order_callbacks=" << listener.orders
              << " historical_trade_callbacks=" << listener.trades << " failed=" << listener.failed
              << " sent_orders=0 sent_cancels=0\n";
    listener.api->startDestroy();
    auto destroyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!listener.destroyed && std::chrono::steady_clock::now() < destroyDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::cout << "DESTROY completed=" << listener.destroyed << '\n';
    // 防止未结束的SDK线程访问已析构监听器；异常销毁走进程退出。
    if (!listener.destroyed) std::_Exit(5);
    return success ? 0 : 4;
}