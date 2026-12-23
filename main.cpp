#include <iostream>
#include <fstream>
#include <string>

int main() {
    std::ifstream msg_file("data/AMZN_2012-06-21_34200000_57600000_message_5.csv");
    std::ifstream ob_file("data/AMZN_2012-06-21_34200000_57600000_orderbook_5.csv");

    if (!msg_file.is_open()) {
        std::cout << "Error: Could not open message CSV!\n";
        return 1;
    }
    if (!ob_file.is_open()) {
        std::cout << "Error: Could not open orderbook CSV!\n";
        return 1;
    }

    std::string msg_line;
    std::string ob_line;
    int row = 1;

    // Read the first 3 rows from both files in lockstep
    while (row <= 3 && std::getline(msg_file, msg_line) && std::getline(ob_file, ob_line)) {
        std::cout << "=== Row " << row << " ===\n";
        std::cout << "Message  : " << msg_line << "\n";
        std::cout << "OrderBook: " << ob_line << "\n\n";
        row++;
    }

    std::cout << "Step 1 complete! Both files read in sync.\n";
    return 0;
}