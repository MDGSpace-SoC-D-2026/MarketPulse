#pragma once

#include "types.hpp"
#include <algorithm>        // For std::min / std::max
#include <initializer_list> // Allows passing a list {a, b, c, d} to std::min()
#include <vector>

// ---------------- STRATEGY INTERFACE (Blueprint) ----------------
// An abstract base class ("interface"). Any future bot (like SmartMarketMaker in Step 8)
// will inherit from IStrategy and implement this exact same on_market_data() function,
// so main.cpp can swap strategies in 1 line without changing the rest of the engine.
class IStrategy {
public:
    virtual ~IStrategy() = default;

    // "= 0" makes this a pure virtual function: child classes MUST provide their own version.
    virtual std::vector<OrderRequest> on_market_data(
        const Message& msg,
        const OrderBookSnapshot& book,
        int64_t current_inventory,
        double free_collateral_ticks,
        const ShadowOrder& active_bid,
        const ShadowOrder& active_ask) = 0;
};

// ---------------- STEP 4 STRATEGY: SIMPLE MARKET MAKER ----------------
// Posts a passive Buy at Best Bid and a passive Sell at Best Ask simultaneously.
class SimpleMarketMaker : public IStrategy {
public:
    explicit SimpleMarketMaker(const SimConfig& config) : config_(config) {}

    // "override" asks the compiler to double-check that this matches IStrategy's signature exactly.
    std::vector<OrderRequest> on_market_data(
        const Message& msg,
        const OrderBookSnapshot& book,
        int64_t current_inventory,
        double free_collateral_ticks,
        const ShadowOrder& active_bid,
        const ShadowOrder& active_ask) override {

        std::vector<OrderRequest> requests; // List of commands to send to ExecutionEngine

        // Never quote if the order book is empty or broken
        if (!book.has_valid_bbo()) return requests;

        // Optional Minimum Spread filter:
        // In Step 4 Naive mode, min_spread_ticks is 0 so this is skipped.
        // In Step 5 Realistic mode, if the spread gets too narrow, we cancel quotes and sit out.
        int64_t spread_ticks = book.asks[0].price - book.bids[0].price;
        if (config_.min_spread_ticks > 0 && spread_ticks < config_.min_spread_ticks) {
            if (active_bid.active) requests.push_back({OrderAction::CANCEL, Side::BUY, 0, 0});
            if (active_ask.active) requests.push_back({OrderAction::CANCEL, Side::SELL, 0, 0});
            return requests;
        }

        int64_t now_ns = msg.timestamp.count();

        // ---------------- 1. DECIDE BUY QUOTE (at Best Bid) ----------------

        // If we are currently SHORT (negative inventory), buying shares back REDUCES risk
        // and frees up collateral—so covering a short is always allowed.
        int64_t cover_short_qty = (current_inventory < 0) ? -current_inventory : 0;

        // How many BRAND NEW long shares can our spare INR collateral afford right now?
        int64_t new_long_qty    = (free_collateral_ticks > 0.0)
            ? static_cast<int64_t>(free_collateral_ticks / static_cast<double>(book.bids[0].price))
            : 0;

        // Total shares we can safely buy right now = shares to cover shorts + affordable new longs
        int64_t buy_afford    = cover_short_qty + new_long_qty;

        // Guardrail: how many more shares can we buy before hitting +max_inventory?
        int64_t buy_room      = config_.max_inventory - current_inventory;

        // Market-impact rule: stay <= 10% of the shares currently resting at Best Bid (at least 1)
        int64_t buy_depth_cap = std::max<int64_t>(1, book.bids[0].size / 10);

        // Final Buy size = the SMALLEST (strictest) of all 4 safety limits!
        int64_t buy_qty       = std::min({config_.max_order_size, buy_depth_cap, buy_room, buy_afford});

        if (buy_qty <= 0) {
            // Either out of cash or hit +max_inventory -> cancel any resting Buy quote
            if (active_bid.active) {
                requests.push_back({OrderAction::CANCEL, Side::BUY, 0, 0});
            }
        } else {
            // Only send a new order if we have no active bid OR the market's Best Bid moved
            bool need_bid = !active_bid.active || (active_bid.price != book.bids[0].price);

            // Cooldown check: wait at least 1 second since our last Bid update to avoid spam
            bool bid_cool = (last_bid_quote_ns_ < 0) ||
                            (now_ns - last_bid_quote_ns_ >= config_.requote_cooldown_ns);

            if (need_bid && bid_cool) {
                requests.push_back({OrderAction::PLACE, Side::BUY, book.bids[0].price, buy_qty});
                last_bid_quote_ns_ = now_ns;
            }
        }

        // ---------------- 2. DECIDE SELL QUOTE (at Best Ask) ----------------

        // If we are currently LONG (positive inventory), selling shares we already own is always allowed.
        int64_t close_long_qty = (current_inventory > 0) ? current_inventory : 0;

        // If short selling is enabled, how many NEW short shares can our spare collateral cover?
        // If allow_shorting is false (cash-only mode), new_short_qty stays 0.
        int64_t new_short_qty  = (config_.allow_shorting && free_collateral_ticks > 0.0)
            ? static_cast<int64_t>(free_collateral_ticks / static_cast<double>(book.asks[0].price))
            : 0;

        // Total shares we can sell = shares we own + new short shares our collateral supports
        int64_t sell_afford    = close_long_qty + new_short_qty;

        // Guardrail: how many more shares can we sell before hitting -max_inventory?
        int64_t sell_room      = config_.max_inventory + current_inventory;

        // Market-impact rule: stay <= 10% of the shares currently resting at Best Ask
        int64_t sell_depth_cap = std::max<int64_t>(1, book.asks[0].size / 10);

        // Final Sell size = the SMALLEST (strictest) of all 4 safety limits!
        int64_t sell_qty       = std::min({config_.max_order_size, sell_depth_cap, sell_room, sell_afford});

        if (sell_qty <= 0) {
            // Either hit -max_inventory or out of shares/collateral -> cancel any resting Sell quote
            if (active_ask.active) {
                requests.push_back({OrderAction::CANCEL, Side::SELL, 0, 0});
            }
        } else {
            // Only send a new order if we have no active ask OR the market's Best Ask moved
            bool need_ask = !active_ask.active || (active_ask.price != book.asks[0].price);
            bool ask_cool = (last_ask_quote_ns_ < 0) ||
                            (now_ns - last_ask_quote_ns_ >= config_.requote_cooldown_ns);

            if (need_ask && ask_cool) {
                requests.push_back({OrderAction::PLACE, Side::SELL, book.asks[0].price, sell_qty});
                last_ask_quote_ns_ = now_ns;
            }
        }

        return requests;
    }

private:
    SimConfig config_;
    int64_t last_bid_quote_ns_ = -1; // -1 means "we haven't quoted yet today"
    int64_t last_ask_quote_ns_ = -1;
};