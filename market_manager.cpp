#include "market_manager.h"
#include <sstream>
#include <iomanip>
#include <stdexcept>

// ─── tiny JSON helpers ──────────────────────────────────────────────────────
static std::string jstr(const std::string& s) {
    return "\"" + s + "\"";
}
static std::string jnum(double v) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(4) << v;
    return ss.str();
}
static std::string jfield(const std::string& k, const std::string& v) {
    return jstr(k) + ":" + v;
}
// ───────────────────────────────────────────────────────────────────────────

MarketManager::MarketManager(Store& store) : store_(store) {
    // Reload persisted markets
    for (auto& m : store_.list_markets()) {
        BookEntry entry;
        entry.market = m;
        for (const auto& order : store_.open_orders(m.id)) {
            entry.book.restore_order(order);
        }
        books_.emplace(m.id, std::move(entry));
    }
}

MarketId MarketManager::create_market(const std::string& ticker) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& [id, e] : books_)
        if (e.market.ticker == ticker) return 0;

    MarketId mid = store_.create_market(ticker);
    if (!mid) return 0;

    BookEntry entry;
    entry.market.id         = mid;
    entry.market.ticker     = ticker;
    entry.market.created_at = now_ms();
    books_.emplace(mid, std::move(entry));
    return mid;
}

std::vector<Market> MarketManager::list_markets() {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<Market> out;
    for (auto& [id, e] : books_) out.push_back(e.market);
    return out;
}

std::vector<MarketEvent> MarketManager::submit_order(Order o) {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<MarketEvent> events;

    auto it = books_.find(o.market_id);
    if (it == books_.end()) {
        MarketEvent e; e.type = MarketEvent::Type::Error;
        e.payload = "{\"error\":\"market not found\"}";
        return {e};
    }
    BookEntry& entry = it->second;

    o.id = store_.next_order_id();
    o.ts = now_ms();
    o.status = OrderStatus::Open;
    store_.save_order(o);

    // Keep the database in sync with every fill/update.
    entry.book.on_trade = [&](const Trade& t) {
        store_.save_trade(t);
        entry.market.last_price = t.price;
        store_.update_market_last_price(t.market_id, t.price);

        MarketEvent ev;
        ev.type      = MarketEvent::Type::Trade;
        ev.market_id = t.market_id;
        ev.payload   = trade_json(t);
        events.push_back(ev);
    };

    entry.book.on_order_update = [&](const Order& updated) {
        store_.update_order(updated);
    };

    auto new_trades = entry.book.add_order(o);
    o.filled_qty = 0.0;
    for (const auto& trade : new_trades) {
        o.filled_qty += trade.qty;
    }
    if (o.filled_qty >= o.qty - 1e-9) {
        o.status = OrderStatus::Filled;
    } else if (o.filled_qty > 1e-9) {
        o.status = OrderStatus::PartiallyFilled;
    } else {
        o.status = (o.type == OrderType::StopLoss || o.type == OrderType::TakeProfit)
            ? OrderStatus::Open
            : OrderStatus::Open;
    }
    store_.update_order(o);

    auto ack_status = [&]() {
        if (o.type == OrderType::StopLoss || o.type == OrderType::TakeProfit) {
            return std::string("pending_trigger");
        }
        if (o.status == OrderStatus::Filled) return std::string("filled");
        if (o.status == OrderStatus::PartiallyFilled) return std::string("partial");
        return std::string("open");
    };

    events.push_back({
        MarketEvent::Type::OrderAck,
        o.market_id,
        order_ack_json(o, ack_status())
    });

    auto process_stop_chain = [&]() {
        while (true) {
            auto triggered = entry.book.check_stops(entry.market.last_price);
            if (triggered.empty()) {
                break;
            }
            for (auto stopped : triggered) {
                stopped.status = OrderStatus::Cancelled;
                store_.update_order(stopped);

                Order spawned = stopped;
                spawned.id = store_.next_order_id();
                spawned.type = OrderType::Limit;
                spawned.ts = now_ms();
                spawned.status = OrderStatus::Open;
                spawned.filled_qty = 0.0;
                store_.save_order(spawned);

                auto spawned_trades = entry.book.add_order(spawned);
                spawned.filled_qty = 0.0;
                for (const auto& trade : spawned_trades) {
                    spawned.filled_qty += trade.qty;
                }
                if (spawned.filled_qty >= spawned.qty - 1e-9) {
                    spawned.status = OrderStatus::Filled;
                } else if (spawned.filled_qty > 1e-9) {
                    spawned.status = OrderStatus::PartiallyFilled;
                }
                store_.update_order(spawned);

                MarketEvent trigger_event;
                trigger_event.type = MarketEvent::Type::StopTriggered;
                trigger_event.market_id = spawned.market_id;
                trigger_event.payload = order_ack_json(spawned, "stop_triggered");
                events.push_back(trigger_event);
            }
        }
    };

    if (!new_trades.empty()) {
        process_stop_chain();
    }

    // Book update after everything settles
    {
        MarketEvent ev;
        ev.type      = MarketEvent::Type::BookUpdate;
        ev.market_id = o.market_id;
        ev.payload   = book_json(o.market_id);
        events.push_back(ev);
    }

    return events;
}

MarketEvent MarketManager::cancel_order(MarketId mid, OrderId oid) {
    std::lock_guard<std::mutex> lk(mtx_);
    MarketEvent ev;
    auto it = books_.find(mid);
    if (it == books_.end()) {
        ev.type    = MarketEvent::Type::Error;
        ev.payload = "{\"error\":\"market not found\"}";
        return ev;
    }
    Order cancelled;
    bool ok = it->second.book.cancel_order(oid, &cancelled);
    if (ok) {
        cancelled.status = OrderStatus::Cancelled;
        store_.update_order(cancelled);
    }
    ev.type      = MarketEvent::Type::OrderAck;
    ev.market_id = mid;
    ev.payload   = "{\"event\":\"order_cancelled\",\"order_id\":" + std::to_string(oid) +
                   ",\"ok\":" + (ok ? "true" : "false") + "}";
    return ev;
}

MarketEvent MarketManager::book_snapshot(MarketId mid) {
    std::lock_guard<std::mutex> lk(mtx_);
    MarketEvent ev;
    ev.type      = MarketEvent::Type::BookUpdate;
    ev.market_id = mid;
    ev.payload   = book_json(mid);
    return ev;
}

std::vector<Trade> MarketManager::recent_trades(MarketId mid) {
    return store_.recent_trades(mid);
}

// ─── JSON serialisation ────────────────────────────────────────────────────

std::string MarketManager::trade_json(const Trade& t) const {
    return "{" +
        jfield("event",         jstr("trade"))   + "," +
        jfield("market_id",     std::to_string(t.market_id))   + "," +
        jfield("price",         jnum(t.price))   + "," +
        jfield("qty",           jnum(t.qty))     + "," +
        jfield("buy_order_id",  std::to_string(t.buy_order_id))  + "," +
        jfield("sell_order_id", std::to_string(t.sell_order_id)) + "," +
        jfield("ts",            std::to_string(t.ts)) +
    "}";
}

std::string MarketManager::book_json(MarketId mid) const {
    auto it = books_.find(mid);
    if (it == books_.end()) return "{}";

    const OrderBook& book = it->second.book;
    auto bids = book.bid_levels(10);
    auto asks = book.ask_levels(10);

    auto levels_str = [&](const std::vector<std::pair<double,double>>& lvls) {
        std::string s = "[";
        for (size_t i = 0; i < lvls.size(); ++i) {
            if (i) s += ",";
            s += "[" + jnum(lvls[i].first) + "," + jnum(lvls[i].second) + "]";
        }
        return s + "]";
    };

    return "{" +
        jfield("event",      jstr("book_update"))            + "," +
        jfield("market_id",  std::to_string(mid))            + "," +
        jfield("last_price", jnum(it->second.market.last_price)) + "," +
        jfield("bids",       levels_str(bids))               + "," +
        jfield("asks",       levels_str(asks))               +
    "}";
}

std::string MarketManager::order_ack_json(const Order& o, const std::string& status) const {
    static const char* sides[]  = {"buy","sell"};
    static const char* types[]  = {"market","limit","stop_loss","take_profit"};
    return "{" +
        jfield("event",      jstr("order_ack"))              + "," +
        jfield("order_id",   std::to_string(o.id))           + "," +
        jfield("market_id",  std::to_string(o.market_id))    + "," +
        jfield("side",       jstr(sides[(int)o.side]))       + "," +
        jfield("type",       jstr(types[(int)o.type]))       + "," +
        jfield("price",      jnum(o.price))                  + "," +
        jfield("trigger",    jnum(o.trigger))                + "," +
        jfield("qty",        jnum(o.qty))                    + "," +
        jfield("filled_qty", jnum(o.filled_qty))             + "," +
        jfield("status",     jstr(status))                   +
    "}";
}

std::string MarketManager::markets_json(const std::vector<Market>& ms) const {
    std::string arr = "[";
    for (size_t i = 0; i < ms.size(); ++i) {
        if (i) arr += ",";
        arr += "{" +
            jfield("id",         std::to_string(ms[i].id))  + "," +
            jfield("ticker",     jstr(ms[i].ticker))         + "," +
            jfield("last_price", jnum(ms[i].last_price))     +
        "}";
    }
    arr += "]";
    return "{" + jfield("event", jstr("markets")) + "," + jfield("markets", arr) + "}";
}
