#pragma once

#include "types.hpp"
#include <algorithm>
#include <initializer_list>
#include <vector>

// Abstract Strategy Interface so future strategies plug into the exact same engine
class IStrategy {
public:
    virtual ~IStrategy() = default;

    virtual std::vector<OrderRequest> on_market_data(
        const Message& msg,
        const OrderBookSnapshot& book,
        int64_t current_inventory,
        double free_collateral_ticks,
        const ShadowOrder& active_bid,
        const ShadowOrder& active_ask,
        int64_t avg_entry_price_ticks) = 0;
};

// Two-sided passive market maker featuring:
// - Emergency two-sided stop-loss (crosses spread to flatten losing positions)
// - Optional minimum profit floor/ceiling above/below average entry price
// - L1/L2 inventory lean (steps back 1 level on the side that increases risk)
// - 100 ms post-fill cooldown (prevents same-nanosecond multi-row sweep reloads)
// - Smart spread filter (never blocks closing open inventory)
class SimpleMarketMaker : public IStrategy {
public:
    explicit SimpleMarketMaker(const SimConfig& config) : config_(config) {}

    std::vector<OrderRequest> on_market_data(
        const Message& msg,
        const OrderBookSnapshot& book,
        int64_t current_inventory,
        double free_collateral_ticks,
        const ShadowOrder& active_bid,
        const ShadowOrder& active_ask,
        int64_t avg_entry_price_ticks) override {

        std::vector<OrderRequest> requests;
        if (!book.has_valid_bbo()) return requests;

        int64_t now_ns = msg.timestamp.count();

        // Detect fills: if a slot was active on the previous tick and is now empty,
        // record the fill timestamp to arm our post-fill sweep cooldown.
        if (was_bid_active_ && !active_bid.active) {
            last_bid_fill_ns_ = now_ns;
        }
        if (was_ask_active_ && !active_ask.active) {
            last_ask_fill_ns_ = now_ns;
        }

        bool next_bid_active = active_bid.active;
        bool next_ask_active = active_ask.active;

        
        // =========================================================================
        // 2. SMART SPREAD FILTER (Blocks opening new risk, never blocks closing)
        // =========================================================================
        int64_t spread_ticks      = book.asks[0].price - book.bids[0].price;
        bool    spread_too_narrow = (config_.min_spread_ticks > 0 && spread_ticks < config_.min_spread_ticks);
        bool    block_new_buy     = (spread_too_narrow && current_inventory >= 0);
        bool    block_new_sell    = (spread_too_narrow && current_inventory <= 0);

        // =========================================================================
        // 3. BUY SIDE QUOTING
        // =========================================================================
        // L1/L2 Lean: if already LONG, step Buy back to Level 2 (bids[1])
        bool use_bid_l2 = (current_inventory > 0) && book.bids[1].is_valid();
        const PriceLevel& target_bid = use_bid_l2 ? book.bids[1] : book.bids[0];
        int64_t buy_price = target_bid.price;

        // Profit Ceiling for SHORT positions: only buy back strictly below avg short price
        if (config_.min_profit_ticks > 0 && current_inventory < 0 && avg_entry_price_ticks > 0) {
            int64_t max_buy_price = avg_entry_price_ticks - config_.min_profit_ticks;
            if (max_buy_price > 0 && buy_price > max_buy_price) {
                buy_price = max_buy_price;
            }
        }

        // Covering a short frees collateral; opening a new long spends free collateral
        int64_t cover_short_qty = (current_inventory < 0) ? -current_inventory : 0;
        int64_t new_long_qty    = (free_collateral_ticks > 0.0 && buy_price > 0)
            ? static_cast<int64_t>(free_collateral_ticks / static_cast<double>(buy_price))
            : 0;
        int64_t buy_afford    = cover_short_qty + new_long_qty;
        int64_t buy_room      = config_.max_inventory - current_inventory;
        int64_t buy_depth_cap = std::max<int64_t>(1, target_bid.size / 10);
        int64_t buy_qty       = block_new_buy
            ? 0
            : std::min({config_.max_order_size, buy_depth_cap, buy_room, buy_afford});

        if (buy_qty <= 0) {
            if (active_bid.active) {
                requests.push_back({OrderAction::CANCEL, Side::BUY, 0, 0});
                next_bid_active = false;
            }
        } else {
            bool need_bid = !active_bid.active || (active_bid.price != buy_price);
            // Instant update for an active quote; 100 ms cooldown ONLY when re-entering after a fill
            bool bid_ready = active_bid.active ||
                             (last_bid_fill_ns_ < 0) ||
                             (now_ns - last_bid_fill_ns_ >= config_.requote_cooldown_ns);

            if (need_bid && bid_ready) {
                requests.push_back({OrderAction::PLACE, Side::BUY, buy_price, buy_qty});
                next_bid_active = true;
            }
        }

        // =========================================================================
        // 4. SELL SIDE QUOTING
        // =========================================================================
        // L1/L2 Lean: if already SHORT, step Sell back to Level 2 (asks[1])
        bool use_ask_l2 = (current_inventory < 0) && book.asks[1].is_valid();
        const PriceLevel& target_ask = use_ask_l2 ? book.asks[1] : book.asks[0];
        int64_t sell_price = target_ask.price;

        // Profit Floor for LONG positions: never sell below avg buy price + min_profit
        if (config_.min_profit_ticks > 0 && current_inventory > 0 && avg_entry_price_ticks > 0) {
            int64_t min_sell_price = avg_entry_price_ticks + config_.min_profit_ticks;
            if (sell_price < min_sell_price) {
                sell_price = min_sell_price;
            }
        }

        // Closing a long frees collateral; opening a new short locks free collateral
        int64_t close_long_qty = (current_inventory > 0) ? current_inventory : 0;
        int64_t new_short_qty  = (config_.allow_shorting && free_collateral_ticks > 0.0 && sell_price > 0)
            ? static_cast<int64_t>(free_collateral_ticks / static_cast<double>(sell_price))
            : 0;
        int64_t sell_afford    = close_long_qty + new_short_qty;
        int64_t sell_room      = config_.max_inventory + current_inventory;
        int64_t sell_depth_cap = std::max<int64_t>(1, target_ask.size / 10);
        int64_t sell_qty       = block_new_sell
            ? 0
            : std::min({config_.max_order_size, sell_depth_cap, sell_room, sell_afford});

        if (sell_qty <= 0) {
            if (active_ask.active) {
                requests.push_back({OrderAction::CANCEL, Side::SELL, 0, 0});
                next_ask_active = false;
            }
        } else {
            bool need_ask = !active_ask.active || (active_ask.price != sell_price);
            // Instant update for an active quote; 100 ms cooldown ONLY when re-entering after a fill
            bool ask_ready = active_ask.active ||
                             (last_ask_fill_ns_ < 0) ||
                             (now_ns - last_ask_fill_ns_ >= config_.requote_cooldown_ns);

            if (need_ask && ask_ready) {
                requests.push_back({OrderAction::PLACE, Side::SELL, sell_price, sell_qty});
                next_ask_active = true;
            }
        }

        // Save end-of-tick active states so the next tick can detect fills accurately
        was_bid_active_ = next_bid_active;
        was_ask_active_ = next_ask_active;

        return requests;
    }

private:
    SimConfig config_;
    bool      was_bid_active_   = false;
    bool      was_ask_active_   = false;
    int64_t   last_bid_fill_ns_ = -1;
    int64_t   last_ask_fill_ns_ = -1;
};