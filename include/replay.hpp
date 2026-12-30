#pragma once

#include "types.hpp"
#include <cstdlib> // For std::strtoll (fast string-to-integer parsing)
#include <fstream> // For std::ifstream (reading files from disk)
#include <string>

class MarketReplay {
public:
    // Constructor: opens both CSV files immediately when MarketReplay is created.
    MarketReplay(const std::string& msg_path, const std::string& book_path)
        : msg_file_(msg_path), book_file_(book_path) {}

    // Returns true only if BOTH files were found and opened successfully.
    bool is_open() const {
        return msg_file_.is_open() && book_file_.is_open();
    }

    // Reads the next matching pair of lines (1 message row + 1 orderbook row).
    // Passes msg and book by reference (&) so we fill the caller's variables directly (zero copying).
    // Returns false when we reach the end of the file.
    bool next(Message& msg, OrderBookSnapshot& book) {
        std::string msg_line, book_line;

        // Read one line from each file at the same time so they never go out of sync.
        while (std::getline(msg_file_, msg_line) && std::getline(book_file_, book_line)) {
            if (msg_line.empty() || book_line.empty()) continue; // Skip blank lines

            if (parse_message_line(msg_line, msg) && parse_book_line(book_line, book)) {
                return true; // Successfully loaded one complete market tick
            }
        }
        return false; // End of files reached
    }

private:
    std::ifstream msg_file_;  // File stream for LOBSTER message CSV
    std::ifstream book_file_; // File stream for LOBSTER orderbook CSV

    // Converts a LOBSTER timestamp string like "34200.017459617" into exact integer nanoseconds.
    // Doing string splitting instead of std::stod() avoids floating-point precision loss.
    static std::chrono::nanoseconds parse_timestamp_ns(const std::string& s) {
        size_t dot = s.find('.');
        int64_t sec = std::stoll(s.substr(0, dot)); // Whole seconds before the decimal point
        int64_t frac_ns = 0;

        if (dot != std::string::npos) {
            std::string frac = s.substr(dot + 1); // Fractional digits after the decimal point

            // Remove any trailing whitespace or Windows '\r' characters
            while (!frac.empty() && (frac.back() < '0' || frac.back() > '9')) {
                frac.pop_back();
            }
            // Nanoseconds have 9 digits: trim if longer, pad with trailing '0's if shorter
            if (frac.size() > 9) frac.resize(9);
            while (frac.size() < 9) frac.push_back('0');

            frac_ns = std::stoll(frac);
        }

        // 1 second = 1,000,000,000 nanoseconds (C++14 lets us use ' as visual digit separators)
        return std::chrono::nanoseconds(sec * 1'000'000'000LL + frac_ns);
    }

    // Fast CSV integer parser: reads one integer starting at pointer 'p', stores it in 'out',
    // and advances 'p' past the comma so the next call reads the next column.
    static bool parse_int64_field(const char*& p, int64_t& out) {
        if (*p == '\0') return false; // Reached end of string unexpectedly
        char* end = nullptr;
        out = std::strtoll(p, &end, 10); // Base-10 conversion; 'end' points right after the number
        if (end == p) return false;      // No digits were found
        if (*end == ',') ++end;          // Hop over the comma to the start of the next field
        p = end;                         // Move caller's pointer forward
        return true;
    }

    // Parses one message row: Timestamp, EventType, OrderID, Size, Price, Direction
    static bool parse_message_line(const std::string& line, Message& msg) {
        size_t comma = line.find(',');
        if (comma == std::string::npos) return false;

        // First column is the timestamp
        msg.timestamp = parse_timestamp_ns(line.substr(0, comma));

        // Point directly to the character right after the first comma
        const char* p = line.c_str() + comma + 1;

        if (!parse_int64_field(p, msg.event_type) ||
            !parse_int64_field(p, msg.order_id)   ||
            !parse_int64_field(p, msg.size)       ||
            !parse_int64_field(p, msg.price)      ||
            !parse_int64_field(p, msg.direction)) {
            return false;
        }

        // Convert raw USD ticks to INR ticks right away so the rest of the app is 100% INR
        msg.price = usd_ticks_to_inr_ticks(msg.price);
        return true;
    }

    // Parses one orderbook row (20 columns = 5 levels * [AskPrice, AskSize, BidPrice, BidSize])
    static bool parse_book_line(const std::string& line, OrderBookSnapshot& book) {
        const char* p = line.c_str();
        for (int i = 0; i < 5; ++i) {
            if (!parse_int64_field(p, book.asks[i].price)) return false;
            if (!parse_int64_field(p, book.asks[i].size))  return false;
            if (!parse_int64_field(p, book.bids[i].price)) return false;
            if (!parse_int64_field(p, book.bids[i].size))  return false;

            // Convert both Ask and Bid prices to INR ticks immediately
            book.asks[i].price = usd_ticks_to_inr_ticks(book.asks[i].price);
            book.bids[i].price = usd_ticks_to_inr_ticks(book.bids[i].price);
        }
        return true;
    }
};