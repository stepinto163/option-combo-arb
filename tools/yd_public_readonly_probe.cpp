#include "ydApi.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

// 只读公共环境探针：不提供任何报单、撤单、调资或权限修改入口。
class ReadOnlyListener final : public YDListener {
public:
    YDApi* api{};
    std::string auth;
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
        int imCount = 0;
        int moCount = 0;
        int subscriptions = 0;
        for (int i = 0; i < api->getInstrumentCount(); ++i) {
            const auto* instrument = api->getInstrument(i);
            std::string name(instrument->InstrumentID);
            if (name.rfind("IM", 0) == 0) ++imCount;
            if (name.rfind("MO", 0) == 0) ++moCount;
            // 仅订阅最多六个铜期货，避免全市场行情订阅负载。
            if (instrument->ProductClass == YD_PC_Futures && name.rfind("cu", 0) == 0 && subscriptions < 6) {
                bool accepted = api->subscribe(instrument);
                std::cout << "SUBSCRIBE instrument=" << name << " accepted=" << accepted << '\n';
                ++subscriptions;
            }
        }
        std::cout << "TARGET_INSTRUMENTS IM=" << imCount << " MO=" << moCount << '\n';
    }
    void notifyCaughtUp() override {
        const auto* account = api->getMyAccount();
        // 仅记录查询是否成功，不打印公共账户余额或历史交易详情。
        std::cout << "CAUGHT_UP account_present=" << (account != nullptr) << '\n';
        caughtUp = true;
    }
    void notifyMarketData(const YDMarketData* quote) override {
        int count = ++quotes;
        if (count <= 3) {
            std::cout << "QUOTE instrument_ref=" << quote->InstrumentRef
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

int main() {
    std::cout << std::unitbuf;
    ReadOnlyListener listener;
    // 公开测试授权码由手册读取后经标准输入传入，不写入源码、命令行或日志。
    if (!std::getline(std::cin, listener.auth) || listener.auth.empty()) return 2;
    std::cout << "SDK_VERSION " << getYDVersion() << '\n';
    const char* config =
        "TradingServerIP=118.190.175.212\nTradingServerPort=41600\n"
        "TradingProtocol=TCP\nTradingServerTimeout=10\nTCPTradingCPUID=-1\n"
        "ConnectTCPMarketData=yes\nTCPMarketDataTimeout=10\nTCPMarketDataCPUID=-1\n"
        "ReceiveUDPMarketData=no\nRecalcMode=off\nTimerCPUID=-1\n";
    listener.api = makeYDApiFromConfig(config);
    if (!listener.api || !listener.api->start(&listener)) {
        std::cout << "START_FAILED\n";
        return 3;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    while (std::chrono::steady_clock::now() < deadline && !listener.failed) {
        if (listener.caughtUp && listener.quotes >= 3) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool success = listener.loginOk && listener.caughtUp && listener.quotes > 0 && !listener.failed;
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