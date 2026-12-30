#pragma once

#include "types.hpp"
#include <algorithm> // For std::max and std::min
#include <cmath>     // For std::llround
#include <cstdlib>   // For std::abs
#include <iomanip>   // For std::fixed and std::setprecision (clean decimal printing)
#include <iostream>
#include <string>

class Portfolio {
public:
    // Constructor: converts the user's starting INR cash into exact integer INR ticks.
    // "explicit" stops C++ from accidentally converting a random number into a Portfolio.
    explicit Portfolio(double starting_cash_inr)
        : starting_cash_ticks_(std::llround(starting_cash_inr * TICKS_PER_INR)),
          cash_ticks_(starting_cash_ticks_) {}

    // Updates cash, inventory, and trade counters every time the bot gets a fill.
    void on_fill(const FillEvent& fill) {
        // Total value of this trade in INR ticks
        int64_t trade_value_ticks = fill.price * fill.size;

        if (fill.side == Side::BUY) {
            cash_ticks_ -= trade_value_ticks; // Buying spends cash...
            inventory_  += fill.size;         // ...and increases shares held (or shrinks a short)
            ++buy_fills_;
        } else {
            cash_ticks_ += trade_value_ticks; // Selling brings cash in...
            inventory_  -= fill.size;         // ...and decreases shares held (goes negative if shorting!)
            ++sell_fills_;
        }

        total_fees_inr_   += fill.fee_inr;
        total_bot_shares_ += static_cast<uint64_t>(fill.size);

        // Track the highest positive (long) and lowest negative (short) share counts hit today
        max_long_inv_  = std::max(max_long_inv_, inventory_);
        max_short_inv_ = std::min(max_short_inv_, inventory_);
    }

    // Mark-to-Market (MtM) Equity = Cash + Current Market Value of Open Shares - Fees.
    // Works automatically for BOTH longs and shorts:
    //   - Long (+10 shares): adds the value of the 10 shares you own.
    //   - Short (-10 shares): subtracts what it would cost to buy back the 10 borrowed shares.
    double equity_ticks(const OrderBookSnapshot& book) const {
        return static_cast<double>(cash_ticks_) +
               static_cast<double>(inventory_) * book.mid_price_ticks() -
               (total_fees_inr_ * TICKS_PER_INR);
    }

    // Free Collateral = how much spare INR buying power is left to open NEW positions.
    // Notice std::abs(inventory_): holding +10 long shares OR -10 short shares both tie up
    // 10 shares' worth of capital as collateral, leaving the rest free for new trades.
    double free_collateral_ticks(const OrderBookSnapshot& book) const {
        double tied_up = static_cast<double>(std::abs(inventory_)) * book.mid_price_ticks();
        return equity_ticks(book) - tied_up;
    }

    // Net Profit or Loss in regular INR = (Current Equity - Starting Cash) / 10,000
    double total_pnl_inr(const OrderBookSnapshot& book) const {
        return (equity_ticks(book) - static_cast<double>(starting_cash_ticks_)) / TICKS_PER_INR;
    }

    // Called on every tick to track Max Drawdown (the worst peak-to-valley drop in PnL).
    void mark_to_market(const OrderBookSnapshot& book) {
        if (!book.has_valid_bbo()) return;

        double pnl = total_pnl_inr(book);
        if (pnl > peak_pnl_inr_) {
            peak_pnl_inr_ = pnl; // New all-time high profit for the day
        }
        double dd = peak_pnl_inr_ - pnl; // How far we have fallen from our best point
        if (dd > max_drawdown_inr_) {
            max_drawdown_inr_ = dd;      // Record the worst drop seen so far
        }
    }

    // Getter so main.cpp can read current inventory without being able to modify it directly
    int64_t inventory() const { return inventory_; }

    // Prints the final end-of-day simulation scorecard in INR
    void print_summary(const OrderBookSnapshot& last_valid_book,
                       uint64_t total_market_volume,
                       const SimConfig& config) const {
        double pnl_inr    = total_pnl_inr(last_valid_book);
        double equity_inr = config.starting_cash_inr + pnl_inr;
        double roi_pct    = (config.starting_cash_inr > 0.0)
            ? (100.0 * pnl_inr / config.starting_cash_inr)
            : 0.0;

        // Participation % checks whether our bot stayed tiny (< 1% of the real day's volume)
        double part_pct   = (total_market_volume > 0)
            ? (100.0 * static_cast<double>(total_bot_shares_) / static_cast<double>(total_market_volume))
            : 0.0;

        std::cout << "================ MarketPulse Step 4: Naive Baseline (INR) ================\n";
        std::cout << std::fixed << std::setprecision(2); // Show 2 decimal places (paise)
        std::cout << "FX Rate Applied      : 1 USD = INR " << config.usd_to_inr << "\n";
        std::cout << "Starting Capital     : INR " << config.starting_cash_inr << "\n";
        std::cout << "Max Inventory Cap    : +/- " << config.max_inventory << " shares\n";
        std::cout << "Short Selling        : " << (config.allow_shorting ? "ENABLED" : "DISABLED (Cash-Only)") << "\n";
        std::cout << "Min Spread Filter    : "
                  << (config.min_spread_ticks == 0 ? "NONE (Naive)" : std::to_string(config.min_spread_ticks) + " INR ticks")
                  << "\n";
        std::cout << "--------------------------------------------------------------------------\n";
        std::cout << "Total Fills          : " << (buy_fills_ + sell_fills_)
                  << " (Buys: " << buy_fills_ << " | Sells: " << sell_fills_ << ")\n";
        std::cout << "Total Bot Volume     : " << total_bot_shares_ << " shares\n";
        std::cout << "Market Participation : " << std::setprecision(3) << part_pct << "% "
                  << (part_pct <= 1.0 ? "(SAFE: under 1% cap)" : "(WARNING: over 1% cap)") << "\n";
        std::cout << std::setprecision(2);
        std::cout << "Inventory Range      : [" << max_short_inv_ << ", +" << max_long_inv_
                  << "] shares (Final: " << inventory_ << ")\n";
        std::cout << "Total Fees Paid      : INR " << total_fees_inr_ << "\n";
        std::cout << "Ending Equity (MtM)  : INR " << equity_inr << "\n";
        std::cout << "Net PnL (MtM)        : INR " << pnl_inr << " (" << roi_pct << "%)\n";
        std::cout << "Max Drawdown         : INR " << max_drawdown_inr_ << "\n";
        std::cout << "==========================================================================\n";
    }

private:
    // Trailing underscore (_) is a C++ naming convention meaning "private class member variable"
    int64_t  starting_cash_ticks_ = 0;
    int64_t  cash_ticks_          = 0;
    int64_t  inventory_           = 0; // Positive = long, Negative = short, 0 = flat
    double   total_fees_inr_      = 0.0;
    uint64_t buy_fills_           = 0;
    uint64_t sell_fills_          = 0;
    uint64_t total_bot_shares_    = 0;
    int64_t  max_long_inv_        = 0;
    int64_t  max_short_inv_       = 0;
    double   peak_pnl_inr_        = 0.0;
    double   max_drawdown_inr_    = 0.0;
};