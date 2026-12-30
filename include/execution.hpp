#pragma once

#include "types.hpp"
#include <algorithm>
#include <cstdlib>
#include <vector>

class ExecutionEngine {
public:
    explicit ExecutionEngine(const SimConfig& config) : config_(config) {}

    // Read-only getters so the Strategy can inspect its own currently resting orders
    const ShadowOrder& active_bid() const { return active_bid_; }
    const ShadowOrder& active_ask() const { return active_ask_; }

    // Processes PLACE and CANCEL requests coming from the Strategy.
    // Acts like an exchange's pre-trade risk gate: double-checks limits before accepting orders.
    void process_requests(const std::vector<OrderRequest>& requests, int64_t current_inventory) {
        for (const auto& req : requests) {
            // Reference (&) picks EITHER active_bid_ OR active_ask_ so we don't duplicate code
            ShadowOrder& slot = (req.side == Side::BUY) ? active_bid_ : active_ask_;

            // Handle CANCEL: wipe the active order slot
            if (req.action == OrderAction::CANCEL) {
                slot.active         = false;
                slot.remaining_size = 0;
                slot.queue_ahead    = 0;
                continue;
            }

            // Safety clamp #1: never exceed calibrated max_order_size (19 shares)
            int64_t qty = std::min(req.size, config_.max_order_size);

            // Safety clamp #2: if shorting is disabled, block selling more shares than we own
            if (!config_.allow_shorting && req.side == Side::SELL) {
                qty = std::min(qty, std::max<int64_t>(0, current_inventory));
            }
            if (qty <= 0) continue; // Ignore invalid 0-share requests

            // Safety clamp #3: reject the order if filling it would break [-max_inventory, +max_inventory]
            int64_t projected_inv = current_inventory + (req.side == Side::BUY ? qty : -qty);
            if (std::abs(projected_inv) > config_.max_inventory) continue;

            // Accept the order and place it into the resting slot
            slot.id             = next_order_id_++;
            slot.side           = req.side;
            slot.price          = req.price;
            slot.remaining_size = qty;
            slot.queue_ahead    = 0; // Zero queue wait in Step 4 Naive mode
            slot.active         = true;
        }
    }

    std::vector<FillEvent> on_market_tick(const Message& msg, const OrderBookSnapshot& book) {
        std::vector<FillEvent> fills;

        // LOBSTER event_type 7 = Trading Halt (exchange paused). Never fill during a halt.
        if (msg.event_type == 7) return fills;

        if (!config_.enable_queue) {
            // ---------------- MATCHING WITHOUT FIFO QUEUE ----------------
            // When enable_partial_fills == false -> Naive full fill on any touch
            // When enable_partial_fills == true  -> Fill only up to msg.size, keep leftover shares resting

            // 1. Check our resting BUY order:
            if (active_bid_.active) {
                // Did an aggressive seller hit a resting Bid at or below our Buy price?
                bool trade_hit = (msg.event_type == 4 && msg.direction == 1 &&
                                  msg.size > 0 && msg.price <= active_bid_.price);

                // Did the market's Best Ask drop to or below our Buy price (order is completely crossed)?
                bool crossed   = (book.asks[0].is_valid() && book.asks[0].price <= active_bid_.price);

                if (trade_hit || crossed) {
                    int64_t fill_qty = 0;

                    if (!config_.enable_partial_fills || crossed) {
                        // Naive mode OR crossed book: fill 100% of whatever shares remain on our order
                        fill_qty = active_bid_.remaining_size;
                    } else {
                        // Partial-fill mode on a normal trade: we can ONLY fill up to the shares
                        // that actually traded in this market message (msg.size).
                        fill_qty = std::min(active_bid_.remaining_size, msg.size);
                    }

                    if (fill_qty > 0) {
                        fills.push_back({msg.timestamp, Side::BUY, active_bid_.price, fill_qty, 0.0});

                        // Subtract only what actually filled; leftover shares stay resting!
                        active_bid_.remaining_size -= fill_qty;

                        // Only deactivate the slot once ALL shares on the order are filled
                        if (active_bid_.remaining_size <= 0) {
                            active_bid_.remaining_size = 0;
                            active_bid_.active = false;
                        }
                    }
                }
            }

            // 2. Check our resting SELL order:
            if (active_ask_.active) {
                // Did an aggressive buyer hit a resting Ask at or above our Sell price?
                bool trade_hit = (msg.event_type == 4 && msg.direction == -1 &&
                                  msg.size > 0 && msg.price >= active_ask_.price);

                // Did the market's Best Bid rise to or above our Sell price (order is completely crossed)?
                bool crossed   = (book.bids[0].is_valid() && book.bids[0].price >= active_ask_.price);

                if (trade_hit || crossed) {
                    int64_t fill_qty = 0;

                    if (!config_.enable_partial_fills || crossed) {
                        // Naive mode OR crossed book: fill 100% of remaining shares
                        fill_qty = active_ask_.remaining_size;
                    } else {
                        // Partial-fill mode: fill at most msg.size shares
                        fill_qty = std::min(active_ask_.remaining_size, msg.size);
                    }

                    if (fill_qty > 0) {
                        fills.push_back({msg.timestamp, Side::SELL, active_ask_.price, fill_qty, 0.0});

                        // Keep any unfilled remainder resting at the same price
                        active_ask_.remaining_size -= fill_qty;

                        if (active_ask_.remaining_size <= 0) {
                            active_ask_.remaining_size = 0;
                            active_ask_.active = false;
                        }
                    }
                }
            }
        } else {
            // STEP 5 HOOK: Realistic FIFO Shadow Queue (orders_behind) + partial fills + MODIFY
        }

        return fills;
    }

private:
    SimConfig   config_;
    ShadowOrder active_bid_;       // Our bot's 1 resting Buy slot
    ShadowOrder active_ask_;       // Our bot's 1 resting Sell slot
    uint64_t    next_order_id_ = 1;
};