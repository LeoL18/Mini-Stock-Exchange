#include "order_book.h"

#include <algorithm>
#include <string>

namespace {
constexpr double kEpsilon = 1e-9;
}

std::vector<Trade> OrderBook::add_order(Order o) {
    o.ts = now_ms();

    if (o.type == OrderType::StopLoss || o.type == OrderType::TakeProfit) {
        stop_orders_.push_back(o);
        if (on_order_update) {
            on_order_update(o);
        }
        return {};
    }

    if (o.type == OrderType::Market) {
        o.price = (o.side == Side::Buy) ? 1e18 : 0.0;
    }

    std::vector<Trade> trades = match(o);

    if (o.type == OrderType::Limit && o.qty - o.filled_qty > kEpsilon) {
        o.status = (o.filled_qty > kEpsilon) ? OrderStatus::PartiallyFilled : OrderStatus::Open;
        insert_resting(o);
        if (on_order_update) {
            on_order_update(o);
        }
    } else {
        if (o.filled_qty >= o.qty - kEpsilon) {
            o.status = OrderStatus::Filled;
        } else if (o.filled_qty > kEpsilon) {
            o.status = OrderStatus::PartiallyFilled;
        }
        if (on_order_update) {
            on_order_update(o);
        }
    }

    return trades;
}

void OrderBook::restore_order(const Order& o) {
    if (o.type == OrderType::StopLoss || o.type == OrderType::TakeProfit) {
        stop_orders_.push_back(o);
        return;
    }

    if (o.type == OrderType::Limit || o.type == OrderType::Market) {
        if (o.side == Side::Buy) {
            bids_[o.price].push_back(o);
        } else {
            asks_[o.price].push_back(o);
        }
    }
}

bool OrderBook::cancel_order(OrderId id, Order* cancelled) {
    auto stop_it = std::find_if(stop_orders_.begin(), stop_orders_.end(),
                                [id](const Order& o) { return o.id == id; });
    if (stop_it != stop_orders_.end()) {
        if (cancelled) {
            *cancelled = *stop_it;
            cancelled->status = OrderStatus::Cancelled;
        }
        stop_orders_.erase(stop_it);
        return true;
    }

    for (auto it = bids_.begin(); it != bids_.end(); ++it) {
        auto& level = it->second;
        auto level_it = std::find_if(level.begin(), level.end(),
                                     [id](const Order& o) { return o.id == id; });
        if (level_it != level.end()) {
            if (cancelled) {
                *cancelled = *level_it;
                cancelled->status = OrderStatus::Cancelled;
            }
            level.erase(level_it);
            if (level.empty()) {
                bids_.erase(it);
            }
            return true;
        }
    }

    for (auto it = asks_.begin(); it != asks_.end(); ++it) {
        auto& level = it->second;
        auto level_it = std::find_if(level.begin(), level.end(),
                                     [id](const Order& o) { return o.id == id; });
        if (level_it != level.end()) {
            if (cancelled) {
                *cancelled = *level_it;
                cancelled->status = OrderStatus::Cancelled;
            }
            level.erase(level_it);
            if (level.empty()) {
                asks_.erase(it);
            }
            return true;
        }
    }

    return false;
}

std::vector<Order> OrderBook::check_stops(double last_price) {
    std::vector<Order> triggered;
    std::vector<Order> remaining;

    for (auto& o : stop_orders_) {
        bool fire = false;
        if (o.type == OrderType::StopLoss) {
            if (o.side == Side::Buy && last_price >= o.trigger) fire = true;
            if (o.side == Side::Sell && last_price <= o.trigger) fire = true;
        } else {
            if (o.side == Side::Buy && last_price <= o.trigger) fire = true;
            if (o.side == Side::Sell && last_price >= o.trigger) fire = true;
        }

        if (fire) {
            triggered.push_back(o);
        } else {
            remaining.push_back(o);
        }
    }

    stop_orders_ = std::move(remaining);
    return triggered;
}

double OrderBook::best_bid() const {
    return bids_.empty() ? 0.0 : bids_.begin()->first;
}

double OrderBook::best_ask() const {
    return asks_.empty() ? 0.0 : asks_.begin()->first;
}

std::vector<std::pair<double, double>> OrderBook::bid_levels(int depth) const {
    std::vector<std::pair<double, double>> out;
    for (auto& [price, level] : bids_) {
        if (static_cast<int>(out.size()) >= depth) break;
        double total = 0.0;
        for (auto& o : level) total += o.qty - o.filled_qty;
        out.push_back({price, total});
    }
    return out;
}

std::vector<std::pair<double, double>> OrderBook::ask_levels(int depth) const {
    std::vector<std::pair<double, double>> out;
    for (auto& [price, level] : asks_) {
        if (static_cast<int>(out.size()) >= depth) break;
        double total = 0.0;
        for (auto& o : level) total += o.qty - o.filled_qty;
        out.push_back({price, total});
    }
    return out;
}

std::vector<Trade> OrderBook::match(Order& aggressor) {
    std::vector<Trade> trades;

    auto try_match = [&](auto& resting_side, auto price_ok) {
        while (aggressor.qty - aggressor.filled_qty > kEpsilon && !resting_side.empty()) {
            auto it = resting_side.begin();
            if (!price_ok(it->first, aggressor.price)) break;

            Level& level = it->second;
            while (!level.empty() && aggressor.qty - aggressor.filled_qty > kEpsilon) {
                Order& resting = level.front();
                const double remain_agg = aggressor.qty - aggressor.filled_qty;
                const double remain_rest = resting.qty - resting.filled_qty;
                const double fill = std::min(remain_agg, remain_rest);

                Trade trade;
                trade.market_id = aggressor.market_id;
                trade.price = resting.price;
                trade.qty = fill;
                trade.ts = now_ms();
                trade.buy_order_id = (aggressor.side == Side::Buy) ? aggressor.id : resting.id;
                trade.sell_order_id = (aggressor.side == Side::Sell) ? aggressor.id : resting.id;

                aggressor.filled_qty += fill;
                resting.filled_qty += fill;
                aggressor.status = (aggressor.filled_qty >= aggressor.qty - kEpsilon)
                    ? OrderStatus::Filled
                    : OrderStatus::PartiallyFilled;
                resting.status = (resting.filled_qty >= resting.qty - kEpsilon)
                    ? OrderStatus::Filled
                    : OrderStatus::PartiallyFilled;

                if (on_trade) on_trade(trade);
                if (on_order_update) {
                    on_order_update(aggressor);
                    on_order_update(resting);
                }
                trades.push_back(trade);

                if (resting.qty - resting.filled_qty < kEpsilon) {
                    level.pop_front();
                }
            }
            if (level.empty()) {
                resting_side.erase(it);
            }
        }
    };

    if (aggressor.side == Side::Buy) {
        try_match(asks_, [](double ask_price, double bid_price) { return bid_price >= ask_price; });
    } else {
        try_match(bids_, [](double bid_price, double ask_price) { return ask_price <= bid_price; });
    }

    return trades;
}

void OrderBook::insert_resting(Order o) {
    if (o.side == Side::Buy) {
        bids_[o.price].push_back(o);
    } else {
        asks_[o.price].push_back(o);
    }
}
