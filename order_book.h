#pragma once
#include "types.h"
#include <map>
#include <deque>
#include <vector>
#include <unordered_map>
#include <functional>

// Price levels: bids sorted descending, asks ascending
// Within a price level: FIFO queue (time priority)

class OrderBook {
public:
    using Level   = std::deque<Order>;
    using BidSide = std::map<double, Level, std::greater<double>>;
    using AskSide = std::map<double, Level, std::less<double>>;

    // Callback fired whenever a trade executes
    std::function<void(const Trade&)> on_trade;
    std::function<void(const Order&)> on_order_update;
    // Callback fired when a stop/tp triggers (price crossed)
    std::function<void(Order)> on_stop_triggered;

    // Returns list of trades generated
    std::vector<Trade> add_order(Order o);
    void restore_order(const Order& o);

    bool cancel_order(OrderId id, Order* cancelled = nullptr);

    // Check pending stops/TPs after a trade at given price
    std::vector<Order> check_stops(double last_price);

    double best_bid() const;
    double best_ask() const;

    // Snapshot for broadcasting
    std::vector<std::pair<double,double>> bid_levels(int depth = 10) const;
    std::vector<std::pair<double,double>> ask_levels(int depth = 10) const;

private:
    BidSide bids_;
    AskSide asks_;

    // Pending stop/TP orders (not yet in book)
    std::vector<Order> stop_orders_;

    std::unordered_map<OrderId, Order*> index_; // fast lookup for cancel

    // Match a new aggressive order against the resting side
    std::vector<Trade> match(Order& aggressor);

    void insert_resting(Order o);
    void remove_from_level(double price, Side side, OrderId id);
};
