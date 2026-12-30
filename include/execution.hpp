#pragma once

#include "types.hpp"
#include <algorithm>
#include <vector>

// Manages invisible "shadow orders" resting alongside the historical LOBSTER book.
// Step 4 uses Naive matching (queue_ahead = 0); Step 5 upgrades queue_ahead to FIFO tracking.
class ExecutionEngine {
public:
    explicit ExecutionEngine(const SimConfig& config) : config_(config) {}

    const ShadowOrder& active_bid() const { return active_bid_; }
    const ShadowOrder& active_ask() const { return active_ask_; }

    // Apply strategy PLACE / CANCEL / MODIFY instructions to our shadow slots
    void apply_requests(const std::vector<OrderRequest>& requests,
                        const OrderBookSnapshot& /*book*/) {
        for (const auto& req : requests) {
            ShadowOrder& slot = (req.side == Side::BUY) ? active_bid_ : active_ask_;

            if (req.action == OrderAction::CANCEL) {
                slot.active         = false;
                slot.remaining_size = 0;
                slot.queue_ahead    = 0;
            } else if (req.action == OrderAction::PLACE || req.action == OrderAction::MODIFY) {
                if (req.size <= 0 || req.price <= 0) continue;
                slot.id             = next_order_id_++;
                slot.side           = req.side;
                slot.price          = req.price;
                slot.remaining_size = req.size;
                slot.queue_ahead    = 0; // Zero queue wait in Step 4 Naive mode
                slot.active         = true;
            }
        }
    }

    // Check whether incoming market tick fills our EXISTING shadow orders
    // (Must always run BEFORE strategy generates new quotes to avoid lookahead bias)
    std::vector<FillEvent> on_market_tick(const Message& msg,
                                          const OrderBookSnapshot& book) {
        std::vector<FillEvent> fills;

        // ---------------- Check Resting BUY Shadow Order ----------------
        if (active_bid_.active && active_bid_.remaining_size > 0) {
            // 1. Crossed book: Best Ask dropped to or below our Buy price (also handles short stop-loss exits)
            bool crossed = book.has_valid_bbo() && (book.asks[0].price <= active_bid_.price);

            // 2. Visible trade execution (Event 4): aggressive seller hit our price or traded strictly below us
            bool traded_through = (msg.event_type == 4) &&
                                  ((msg.direction == 1 && msg.price <= active_bid_.price) ||
                                   (msg.price < active_bid_.price));

            if (crossed || traded_through) {
                int64_t fill_qty = active_bid_.remaining_size;
                if (config_.enable_partial_fills) {
                    int64_t avail = traded_through ? msg.size : book.asks[0].size;
                    fill_qty      = std::min(active_bid_.remaining_size, avail);
                }

                if (fill_qty > 0) {
                    fills.push_back({
                        active_bid_.id,
                        Side::BUY,
                        active_bid_.price,
                        fill_qty,
                        msg.timestamp,
                        0 // Zero fees in Step 4 Naive mode
                    });
                    active_bid_.remaining_size -= fill_qty;
                    if (active_bid_.remaining_size <= 0) {
                        active_bid_.active = false;
                    }
                }
            }
        }

        // ---------------- Check Resting SELL Shadow Order ----------------
        if (active_ask_.active && active_ask_.remaining_size > 0) {
            // 1. Crossed book: Best Bid rose to or above our Sell price (also handles long stop-loss exits)
            bool crossed = book.has_valid_bbo() && (book.bids[0].price >= active_ask_.price);

            // 2. Visible trade execution (Event 4): aggressive buyer lifted our price or traded strictly above us
            bool traded_through = (msg.event_type == 4) &&
                                  ((msg.direction == -1 && msg.price >= active_ask_.price) ||
                                   (msg.price > active_ask_.price));

            if (crossed || traded_through) {
                int64_t fill_qty = active_ask_.remaining_size;
                if (config_.enable_partial_fills) {
                    int64_t avail = traded_through ? msg.size : book.bids[0].size;
                    fill_qty      = std::min(active_ask_.remaining_size, avail);
                }

                if (fill_qty > 0) {
                    fills.push_back({
                        active_ask_.id,
                        Side::SELL,
                        active_ask_.price,
                        fill_qty,
                        msg.timestamp,
                        0 // Zero fees in Step 4 Naive mode
                    });
                    active_ask_.remaining_size -= fill_qty;
                    if (active_ask_.remaining_size <= 0) {
                        active_ask_.active = false;
                    }
                }
            }
        }

        return fills;
    }

private:
    SimConfig   config_;
    ShadowOrder active_bid_{}; // Our bot's resting Buy slot
    ShadowOrder active_ask_{}; // Our bot's resting Sell slot
    uint64_t    next_order_id_ = 1;
};