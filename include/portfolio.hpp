#pragma once

#include "types.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <sstream>

// Tracks cash, inventory, average open entry price, Mark-to-Market equity,
// symmetrical short/long collateral, and max drawdown in exact INR ticks.
class Portfolio {
public:
    explicit Portfolio(const SimConfig& config)
        : starting_cash_ticks_(static_cast<int64_t>(std::llround(config.starting_cash_inr * TICKS_PER_INR))),
          cash_ticks_(starting_cash_ticks_),
          peak_equity_ticks_(static_cast<double>(starting_cash_ticks_)) {}

    // Process an executed fill and update average open entry price, cash, and inventory
    void on_fill(const FillEvent& fill) {
        // --- 1. Update weighted average entry price of our currently open position ---
        int64_t old_inv    = inventory_;
        int64_t signed_qty = (fill.side == Side::BUY) ? fill.size : -fill.size;
        int64_t new_inv    = old_inv + signed_qty;

        if (new_inv == 0) {
            // Position is completely flat -> reset entry price
            avg_entry_price_ticks_ = 0;
        } else if (old_inv == 0 || (old_inv > 0 && new_inv < 0) || (old_inv < 0 && new_inv > 0)) {
            // Opening a fresh position from 0, or flipping directly across 0
            avg_entry_price_ticks_ = fill.price;
        } else if ((old_inv > 0 && signed_qty > 0) || (old_inv < 0 && signed_qty < 0)) {
            // Adding shares to the same side -> compute weighted average cost basis
            double total_cost =
                static_cast<double>(std::abs(old_inv)) * static_cast<double>(avg_entry_price_ticks_) +
                static_cast<double>(fill.size)         * static_cast<double>(fill.price);
            avg_entry_price_ticks_ = std::llround(total_cost / static_cast<double>(std::abs(new_inv)));
        }
        // Partially reducing an open position keeps avg_entry_price_ticks_ unchanged.

        // --- 2. Update cash and share count ---
        int64_t notional_ticks = fill.price * fill.size;
        if (fill.side == Side::BUY) {
            cash_ticks_ -= notional_ticks;
            ++buy_fills_;
        } else {
            cash_ticks_ += notional_ticks;
            ++sell_fills_;
        }
        cash_ticks_ -= fill.fee_ticks;

        inventory_        = new_inv;
        total_fees_ticks_ += fill.fee_ticks;
        ++total_fills_;
        total_bot_volume_ += static_cast<uint64_t>(fill.size);

        // --- 3. Track intraday inventory extremes ---
        min_inventory_ = std::min(min_inventory_, inventory_);
        max_inventory_ = std::max(max_inventory_, inventory_);
    }

    // Live Mark-to-Market equity = Cash + (Inventory * MidPrice)
    double equity_ticks(const OrderBookSnapshot& book) const {
        return static_cast<double>(cash_ticks_) +
               static_cast<double>(inventory_) * book.mid_price_ticks();
    }

    // Symmetrical 100% collateral model for BOTH longs and shorts:
    // Every open share (long OR short) locks up 100% of its market value as collateral.
    double free_collateral_ticks(const OrderBookSnapshot& book) const {
        double eq     = equity_ticks(book);
        double locked = static_cast<double>(std::abs(inventory_)) * book.mid_price_ticks();
        return std::max(0.0, eq - locked);
    }

    // Update running peak equity and worst peak-to-trough drawdown
    void update_mtm(const OrderBookSnapshot& book) {
        if (!book.has_valid_bbo()) return;
        double eq = equity_ticks(book);
        if (eq > peak_equity_ticks_) {
            peak_equity_ticks_ = eq;
        }
        double dd = peak_equity_ticks_ - eq;
        if (dd > max_drawdown_ticks_) {
            max_drawdown_ticks_ = dd;
        }
    }

    int64_t inventory() const { return inventory_; }
    int64_t avg_entry_price_ticks() const { return avg_entry_price_ticks_; }

    double total_pnl_inr(const OrderBookSnapshot& book) const {
        return (equity_ticks(book) - static_cast<double>(starting_cash_ticks_)) / TICKS_PER_INR;
    }

    void print_summary(const OrderBookSnapshot& final_book,
                       uint64_t total_market_volume,
                       const SimConfig& config) const {
        double start_inr  = static_cast<double>(starting_cash_ticks_) / TICKS_PER_INR;
        double end_eq_inr = equity_ticks(final_book) / TICKS_PER_INR;
        double pnl_inr    = end_eq_inr - start_inr;
        double roi_pct    = (start_inr > 0.0) ? (pnl_inr / start_inr) * 100.0 : 0.0;
        double dd_inr     = max_drawdown_ticks_ / TICKS_PER_INR;
        double fees_inr   = static_cast<double>(total_fees_ticks_) / TICKS_PER_INR;
        double part_pct   = (total_market_volume > 0)
            ? (static_cast<double>(total_bot_volume_) / static_cast<double>(total_market_volume)) * 100.0
            : 0.0;

        auto fmt_inr = [](int64_t ticks) -> std::string {
            if (ticks == 0) return "DISABLED";
            std::ostringstream oss;
            oss << "INR " << std::fixed << std::setprecision(2)
                << (static_cast<double>(ticks) / TICKS_PER_INR);
            return oss.str();
        };

        std::cout << std::fixed << std::setprecision(2);
        std::cout << "\n================ MarketPulse Step 4: Naive Baseline (INR) ================\n";
        std::cout << "FX Rate Applied      : 1 USD = INR " << config.usd_to_inr << "\n";
        std::cout << "Starting Capital     : INR " << start_inr << "\n";
        std::cout << "Max Inventory Cap    : +/- " << config.max_inventory << " shares\n";
        std::cout << "Short Selling        : " << (config.allow_shorting ? "ENABLED" : "DISABLED") << "\n";
        std::cout << "Min Spread Filter    : "
                  << (config.min_spread_ticks == 0 ? "NONE (Naive)" : fmt_inr(config.min_spread_ticks)) << "\n";
        std::cout << "Min Profit Floor     : " << fmt_inr(config.min_profit_ticks) << "\n";
        
        std::cout << "--------------------------------------------------------------------------\n";
        std::cout << "Total Fills          : " << total_fills_
                  << " (Buys: " << buy_fills_ << " | Sells: " << sell_fills_ << ")\n";
        std::cout << "Total Bot Volume     : " << total_bot_volume_ << " shares\n";
        std::cout << "Market Participation : " << std::setprecision(3) << part_pct << "%"
                  << (part_pct > 1.0 ? " (WARNING: over 1% cap)" : " (OK)") << "\n";
        std::cout << std::setprecision(2);
        std::cout << "Inventory Range      : [" << min_inventory_ << ", +" << max_inventory_
                  << "] shares (Final: " << inventory_ << ")\n";
        std::cout << "Total Fees Paid      : INR " << fees_inr << "\n";
        std::cout << "Ending Equity (MtM)  : INR " << end_eq_inr << "\n";
        std::cout << "Net PnL (MtM)        : INR " << pnl_inr << " (" << roi_pct << "%)\n";
        std::cout << "Max Drawdown         : INR " << dd_inr << "\n";
    }

private:
    int64_t  starting_cash_ticks_   = 0;
    int64_t  cash_ticks_            = 0;
    int64_t  inventory_             = 0;
    int64_t  avg_entry_price_ticks_ = 0; // Weighted average INR-tick cost of currently open shares

    uint64_t total_fills_           = 0;
    uint64_t buy_fills_             = 0;
    uint64_t sell_fills_            = 0;
    uint64_t total_bot_volume_      = 0;
    int64_t  total_fees_ticks_      = 0;

    int64_t  min_inventory_         = 0;
    int64_t  max_inventory_         = 0;
    double   peak_equity_ticks_     = 0.0;
    double   max_drawdown_ticks_    = 0.0;
};