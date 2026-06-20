#pragma once
#include "types.h"
#include "order_book.h"
#include "store.h"
#include <unordered_map>
#include <mutex>
#include <functional>
#include <memory>

struct MarketEvent {
    enum class Type { Trade, BookUpdate, OrderAck, Error, Markets, StopTriggered };
    Type        type;
    MarketId    market_id = 0;
    std::string payload;  // JSON
};

class MarketManager {
public:
    explicit MarketManager(Store& store);

    // Returns market_id or 0 on failure (ticker already exists)
    MarketId create_market(const std::string& ticker);

    std::vector<Market> list_markets();

    // Submit order → returns events to broadcast
    std::vector<MarketEvent> submit_order(Order o);

    // Cancel → returns event
    MarketEvent cancel_order(MarketId mid, OrderId oid);

    // Produce a book_update event for a market
    MarketEvent book_snapshot(MarketId mid);

    // Recent trades for a market (on join)
    std::vector<Trade> recent_trades(MarketId mid);

private:
    Store&    store_;
    std::mutex mtx_;

    struct BookEntry {
        Market     market;
        OrderBook  book;
    };
    std::unordered_map<MarketId, BookEntry> books_;

    std::string trade_json(const Trade& t) const;
    std::string book_json(MarketId mid) const;
    std::string order_ack_json(const Order& o, const std::string& status) const;
    std::string markets_json(const std::vector<Market>& ms) const;
};
