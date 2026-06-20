#pragma once
#include "types.h"
#include <sqlite3.h>
#include <string>
#include <vector>

class Store {
public:
    explicit Store(const std::string& path);
    ~Store();

    // Markets
    MarketId create_market(const std::string& ticker);
    std::vector<Market> list_markets();
    void update_market_last_price(MarketId mid, double last_price);

    // Orders
    OrderId  save_order(const Order& o);   // inserts, returns rowid
    void     update_order(const Order& o);
    std::vector<Order> open_orders(MarketId mid);

    // Trades
    void save_trade(const Trade& t);
    std::vector<Trade> recent_trades(MarketId mid, int limit = 50);

    // Atomic id generation
    OrderId  next_order_id();
    MarketId next_market_id();

private:
    sqlite3* db_ = nullptr;
    void exec(const std::string& sql);
    void init_schema();
    bool column_exists(const std::string& table, const std::string& column);
};
